// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "TransactionLog.h"
#include "DataStorageCodec.h"
#include "ListOfCommands.h"
#include "RenderPage2D.h"
#include "विश्वकर्मा.h"
#include "डेटा-सामान्य-2D.h"
#include "डेटा-सामान्य-3D.h"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <mutex>
#include <unordered_set>
#include <vector>

namespace {

using VishwakarmaStorage::ObjectType;
using VishwakarmaStorageCodec::DecodeObjectPayload;
using VishwakarmaStorageCodec::EncodeObjectPayload;

TransactionWorld WorldForObjectType(ObjectType type) {
    if (VishwakarmaStorage::IsGeometry3DObjectType(type)) return TransactionWorld::World3D;
    if (VishwakarmaStorage::IsGeometry2DObjectType(type) ||
        VishwakarmaStorage::IsAsset2DObjectType(type) ||
        VishwakarmaStorage::IsLayer2DObjectType(type)) {
        return TransactionWorld::World2D;
    }
    return TransactionWorld::Logical;
}

ResolvedObject ResolveInWorld(const DATASETTAB& tab, TransactionWorld world, uint64_t objectId) {
    switch (world) {
    case TransactionWorld::World3D: return FindGeometryObject3D(tab, objectId);
    case TransactionWorld::World2D: return FindGeometryObject2D(tab, objectId);
    case TransactionWorld::Logical: return FindLogicalObject(tab, objectId);
    default:                        return ResolveObject(tab, objectId);
    }
}

void RemoveIdsFrom3DSelection(DATASETTAB& tab, const std::unordered_set<uint64_t>& ids) {
    if (ids.empty()) return;
    std::lock_guard<std::mutex> lock(tab.selection.selectedMutex);
    auto& sel = tab.selection.selectedObjectIds;
    sel.erase(std::remove_if(sel.begin(), sel.end(),
        [&](uint64_t id) { return ids.count(id) != 0; }), sel.end());
}

void RemoveIdsFrom2DSelection(DATASETTAB& tab, const std::unordered_set<uint64_t>& ids) {
    if (ids.empty() || !tab.cad2d) return;
    std::vector<uint64_t> snapshot;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(tab.cad2d->selection2DMutex);
        for (uint64_t id : ids) {
            if (tab.cad2d->selectedObjectIds.erase(id) > 0) changed = true;
        }
        if (changed) {
            snapshot.assign(tab.cad2d->selectedObjectIds.begin(), tab.cad2d->selectedObjectIds.end());
        }
    }
    if (changed) {
        const uint64_t activePage = Cad2DFindTargetPage2DMemoryId(tab);
        EnqueueCad2DSelectionSnapshot(tab.tabID, activePage, std::move(snapshot));
    }
}

// Applies a committed transaction in reverse (isUndo == true) or forward (isUndo == false).
bool ApplyTransaction(DATASETTAB& tab, bool isUndo) {
    if (!tab.sessionEditable.load(std::memory_order_acquire)) {
#ifdef _DEBUG
        std::cout << "[undo][warn] tab " << tab.tabID << ": " << (isUndo ? "Undo" : "Redo")
                  << " refused because sessionEditable is false." << std::endl;
#endif
        RefreshUndoAtomics(tab);
        return false;
    }

    TRANSACTION_RECORD* tx = isUndo ? tab.undoLog.PeekUndo() : tab.undoLog.PeekRedo();
    if (!tx || tx->changeCount == 0 || !tx->changes) {
        RefreshUndoAtomics(tab);
        return false;
    }

    const uint32_t count = tx->changeCount;
    auto indexAt = [&](uint32_t step) -> uint32_t {
        return isUndo ? (count - 1 - step) : step;
    };

    // Pass 1: Read-only validation across ALL change records (atomic refusal on version mismatch).
    // Engineering thread is the sole writer of storageObjects*, so resolution needs no lock.
    std::vector<META_DATA*> resolvedObjects(count, nullptr);
    for (uint32_t step = 0; step < count; ++step) {
        const uint32_t idx = indexAt(step);
        const OBJECT_CHANGE_RECORD& rec = tx->changes[idx];
        const auto world = static_cast<TransactionWorld>(rec.world);
        ResolvedObject res = ResolveInWorld(tab, world, rec.objectId);
        if (!res || !res.object) {
#ifdef _DEBUG
            std::cout << "[undo][warn] tab " << tab.tabID << ": " << (isUndo ? "Undo" : "Redo")
                      << " refused — object " << rec.objectId << " not found." << std::endl;
#endif
            return false;
        }
        if (res.object->dataVersion != rec.guardVersion) {
#ifdef _DEBUG
            std::cout << "[undo][warn] tab " << tab.tabID << ": " << (isUndo ? "Undo" : "Redo")
                      << " refused — guardVersion mismatch on object " << rec.objectId
                      << " (expected " << rec.guardVersion
                      << ", live " << res.object->dataVersion << ")." << std::endl;
#endif
            return false;
        }
        resolvedObjects[idx] = res.object;
    }

    // Track GPU updates and selection removals to ship cleanly after releasing storageObjectsMutex.
    struct Pending3DGpuOp {
        CommandToCopyThreadType cmdType;
        ObjectType objectType;
        META_DATA* object;
        uint64_t memoryId;
        uint64_t containerMemoryId;
    };
    std::vector<Pending3DGpuOp> ops3D;
    std::vector<CommandToCopyThread2D> cmds2D;
    std::unordered_set<uint64_t> dirtyTextContainers2D;
    std::vector<std::pair<uint64_t, uint16_t>> dirtyLayers2D;
    std::unordered_set<uint64_t> dirtyAllPages2D;
    std::unordered_set<uint64_t> deleted3DIds;
    std::unordered_set<uint64_t> deleted2DIds;
    std::vector<uint8_t> decodeScratch;

    // Pass 2: Mutate CPU arena state under brief storageObjectsMutex lock.
    {
        std::unique_lock<std::mutex> lock;
        if (tab.storageObjectsMutex) {
            lock = std::unique_lock<std::mutex>(*tab.storageObjectsMutex);
        }

        for (uint32_t step = 0; step < count; ++step) {
            const uint32_t idx = indexAt(step);
            OBJECT_CHANGE_RECORD& rec = tx->changes[idx];
            META_DATA* obj = resolvedObjects[idx];
            const auto op = static_cast<TransactionOpType>(rec.operationType);
            const auto world = static_cast<TransactionWorld>(rec.world);
            const ObjectType objType = static_cast<ObjectType>(rec.objectType);

            if (op == TransactionOpType::Update) {
                const std::byte* slab = isUndo ? tx->beforeSlab : tx->afterSlab;
                const uint32_t offset = isUndo ? rec.beforeOffset : rec.afterOffset;
                const uint32_t size   = isUndo ? rec.beforeSize   : rec.afterSize;
                const uint32_t slabBytes = isUndo ? tx->beforeSlabBytes : tx->afterSlabBytes;

                if (size > 0 && slab && (offset + size) <= slabBytes) {
                    decodeScratch.resize(size);
                    std::memcpy(decodeScratch.data(), slab + offset, size);
                } else {
                    decodeScratch.clear();
                }

                if (!DecodeObjectPayload(objType, decodeScratch, obj)) {
#ifdef _DEBUG
                    std::cout << "[undo][warn] tab " << tab.tabID
                              << ": DecodeObjectPayload failed for object " << rec.objectId
                              << " (type " << rec.objectType << ")." << std::endl;
#endif
                    continue;
                }

                obj->memoryIDGenerator = isUndo ? rec.generatorIdBefore : rec.generatorIdAfter;
                obj->dataVersion++;
                rec.guardVersion = obj->dataVersion;

                if (world == TransactionWorld::World3D) {
                    ops3D.push_back({ CommandToCopyThreadType::MODIFY, objType, obj,
                        obj->memoryID, obj->memoryIDContainer });
                } else if (objType == ObjectType::Layer2D && obj->memoryIDContainer != 0) {
                    const auto* layer = static_cast<const Cad2DLayerRecordCPU*>(obj);
                    dirtyLayers2D.push_back({ layer->memoryIDContainer, layer->layerIndex });
                } else if (objType == ObjectType::Page2D) {
                    dirtyAllPages2D.insert(obj->memoryID);
                } else if (world == TransactionWorld::World2D &&
                           VishwakarmaStorage::IsGeometry2DObjectType(objType) &&
                           obj->memoryIDContainer != 0) {
                    if (objType == ObjectType::Text2D) {
                        dirtyTextContainers2D.insert(obj->memoryIDContainer);
                    } else {
                        if (objType == ObjectType::Dimension2D || objType == ObjectType::Leader2D ||
                            objType == ObjectType::Grid2D || objType == ObjectType::Table2D ||
                            objType == ObjectType::Paragraph2D) {
                            dirtyTextContainers2D.insert(obj->memoryIDContainer);
                        }
                        CommandToCopyThread2D cmd{};
                        if (Cad2DBuildGpuCommandForObject(tab, objType, obj, true, cmd)) {
                            cmds2D.push_back(std::move(cmd));
                        }
                    }
                }
            } else {
                // Insert on Undo or SoftDelete on Redo -> becomes deleted.
                // Insert on Redo or SoftDelete on Undo -> becomes live (restored UNSELECTED).
                const bool becomingDeleted =
                    (op == TransactionOpType::Insert && isUndo) ||
                    (op == TransactionOpType::SoftDelete && !isUndo);

                obj->isDeleted = becomingDeleted;
                obj->dataVersion++;
                rec.guardVersion = obj->dataVersion;

                if (world == TransactionWorld::World3D) {
                    if (becomingDeleted) {
                        deleted3DIds.insert(obj->memoryID);
                        ops3D.push_back({ CommandToCopyThreadType::REMOVE, objType, obj,
                            obj->memoryID, obj->memoryIDContainer });
                    } else {
                        ops3D.push_back({ CommandToCopyThreadType::ADD, objType, obj,
                            obj->memoryID, obj->memoryIDContainer });
                    }
                } else if (objType == ObjectType::Layer2D && obj->memoryIDContainer != 0) {
                    const auto* layer = static_cast<const Cad2DLayerRecordCPU*>(obj);
                    dirtyLayers2D.push_back({ layer->memoryIDContainer, layer->layerIndex });
                } else if (world == TransactionWorld::World2D &&
                           VishwakarmaStorage::IsGeometry2DObjectType(objType) &&
                           obj->memoryIDContainer != 0) {
                    if (becomingDeleted) {
                        deleted2DIds.insert(obj->memoryID);
                        if (objType == ObjectType::Text2D) {
                            dirtyTextContainers2D.insert(obj->memoryIDContainer);
                        } else {
                            if (objType == ObjectType::Dimension2D || objType == ObjectType::Leader2D ||
                                objType == ObjectType::Grid2D || objType == ObjectType::Table2D ||
                                objType == ObjectType::Paragraph2D) {
                                dirtyTextContainers2D.insert(obj->memoryIDContainer);
                            }
                            CommandToCopyThread2D cmd{};
                            cmd.type = CommandToCopyThread2DType::HideObject;
                            cmd.id = obj->memoryID;
                            cmd.tabID = tab.tabID;
                            cmd.containerMemoryId = obj->memoryIDContainer;
                            cmds2D.push_back(std::move(cmd));
                        }
                    } else {
                        if (objType == ObjectType::Text2D) {
                            dirtyTextContainers2D.insert(obj->memoryIDContainer);
                        } else {
                            if (objType == ObjectType::Dimension2D || objType == ObjectType::Leader2D ||
                                objType == ObjectType::Grid2D || objType == ObjectType::Table2D ||
                                objType == ObjectType::Paragraph2D) {
                                dirtyTextContainers2D.insert(obj->memoryIDContainer);
                            }
                            CommandToCopyThread2D cmd{};
                            if (Cad2DBuildGpuCommandForObject(tab, objType, obj, false, cmd)) {
                                cmds2D.push_back(std::move(cmd));
                            }
                        }
                    }
                }
            }
        }
    } // Release storageObjectsMutex before geometry generation & GPU queue pushes.

    // Clean selection for deleted objects (restored objects deliberately stay unselected).
    RemoveIdsFrom3DSelection(tab, deleted3DIds);
    RemoveIdsFrom2DSelection(tab, deleted2DIds);

    // Ship batched 3D GPU commands under one lock.
    if (!ops3D.empty()) {
        std::vector<CommandToCopyThread> cmds3D;
        cmds3D.reserve(ops3D.size());
        for (const Pending3DGpuOp& op3D : ops3D) {
            CommandToCopyThread cmd;
            cmd.type = op3D.cmdType;
            cmd.id = op3D.memoryId;
            cmd.tabID = tab.tabID;
            cmd.containerMemoryId = op3D.containerMemoryId;
            if (op3D.cmdType == CommandToCopyThreadType::ADD ||
                op3D.cmdType == CommandToCopyThreadType::MODIFY) {
                GeometryData geo;
                if (!GeometryForObject(op3D.objectType, op3D.object, geo)) {
                    continue;
                }
                cmd.geometry = std::move(geo);
            }
            cmds3D.push_back(std::move(cmd));
        }
        if (!cmds3D.empty()) {
            {
                std::lock_guard<std::mutex> lock(toCopyThreadMutex);
                for (CommandToCopyThread& cmd : cmds3D) {
                    commandToCopyThreadQueue.push(std::move(cmd));
                }
            }
            toCopyThreadCV.notify_one();
        }
    }

    // Ship batched 2D GPU commands + at most one text rebuild per affected Page2D container.
    if (!cmds2D.empty()) {
        EnqueueCad2DGpuCommandBatch(cmds2D);
    }
    for (uint64_t containerId : dirtyTextContainers2D) {
        Cad2DRebuildContainerTextForGpu(tab, containerId);
    }
    for (const auto& lp : dirtyLayers2D) {
        Cad2DRefreshPageForLayer(tab, lp.first, lp.second);
    }
    for (uint64_t pageId : dirtyAllPages2D) {
        Cad2DRefreshPageAllObjects(tab, pageId);
    }

    // Advance ring cursor & publish UI atomics.
    if (isUndo) tab.undoLog.StepUndoCursor();
    else        tab.undoLog.StepRedoCursor();
    RefreshUndoAtomics(tab);
    return true;
}

} // namespace

uint64_t ComputeDefaultUndoRamBudgetBytes() {
    MEMORYSTATUSEX memStatus{};
    memStatus.dwLength = sizeof(memStatus);
    if (!GlobalMemoryStatusEx(&memStatus) || memStatus.ullTotalPhys == 0) {
        return MV_UNDO_RAM_BUDGET_MIN_BYTES;
    }
    const uint64_t pctBytes = (memStatus.ullTotalPhys * MV_UNDO_RAM_BUDGET_PERCENT) / 100ull;
    return std::clamp(pctBytes, MV_UNDO_RAM_BUDGET_MIN_BYTES, MV_UNDO_RAM_BUDGET_MAX_BYTES);
}

void InitTransactionLogForTab(DATASETTAB& tab) {
    tab.undoLog.Clear();
    tab.undoLog.InitBudget(ComputeDefaultUndoRamBudgetBytes());
    tab.sessionEditable.store(true, std::memory_order_release);
    RefreshUndoAtomics(tab);
}

void ClearTransactionLog(DATASETTAB& tab) {
    tab.undoLog.Clear();
    RefreshUndoAtomics(tab);
}

void RefreshUndoAtomics(DATASETTAB& tab) {
    const bool editable = tab.sessionEditable.load(std::memory_order_acquire);
    tab.canUndo.store(editable && tab.undoLog.CanUndo(), std::memory_order_release);
    tab.canRedo.store(editable && tab.undoLog.CanRedo(), std::memory_order_release);
}

void TransactionBegin(DATASETTAB& tab, Commands commandId, TransactionKind transactionKind) {
    OpenTransactionState& open = tab.undoLog.openTx;
    if (open.active) {
#ifdef _DEBUG
        std::cout << "[undo][warn] tab " << tab.tabID
                  << ": TransactionBegin called while another transaction is already open (cmd "
                  << open.commandId << "). Aborting stale open transaction." << std::endl;
#endif
        open.Reset();
    }
    open.active = true;
    open.commandId = static_cast<uint32_t>(commandId);
    open.transactionKind = static_cast<uint16_t>(transactionKind);
}

void RecordObjectChange(DATASETTAB& tab, uint64_t objectId, TransactionOpType operationType,
    ObjectType objectType) {
    OpenTransactionState& open = tab.undoLog.openTx;
    if (!open.active || objectId == 0) {
#ifdef _DEBUG
        std::cout << "[undo][warn] tab " << tab.tabID
                  << ": RecordObjectChange called without an active transaction (objectId="
                  << objectId << ")." << std::endl;
#endif
        return;
    }

    // First capture wins within a single transaction (undo-redo.md §4).
    if (!open.recordedObjectIds.insert(objectId).second) {
        return;
    }

    const TransactionWorld world = WorldForObjectType(objectType);
    ResolvedObject resolved = ResolveInWorld(tab, world, objectId);
    if (!resolved || !resolved.object) {
#ifdef _DEBUG
        std::cout << "[undo][warn] tab " << tab.tabID
                  << ": RecordObjectChange could not resolve object " << objectId << "." << std::endl;
#endif
        open.recordedObjectIds.erase(objectId);
        return;
    }

    META_DATA* obj = resolved.object;
    OBJECT_CHANGE_RECORD rec{};
    rec.objectId = obj->memoryID;
    rec.containerMemoryId = obj->memoryIDContainer;
    rec.generatorIdBefore = obj->memoryIDGenerator;
    rec.generatorIdAfter = obj->memoryIDGenerator;
    rec.objectType = static_cast<uint16_t>(VishwakarmaStorage::ToNumber(objectType));
    rec.operationType = static_cast<uint8_t>(operationType);
    rec.world = static_cast<uint8_t>(world);

    if (operationType == TransactionOpType::Update) {
        std::vector<uint8_t> encoded;
        if (!EncodeObjectPayload(objectType, obj, encoded)) {
#ifdef _DEBUG
            std::cout << "[undo][warn] tab " << tab.tabID
                      << ": RecordObjectChange failed to encode beforePayload for object "
                      << objectId << "." << std::endl;
#endif
            open.recordedObjectIds.erase(objectId);
            return;
        }
        rec.beforeOffset = static_cast<uint32_t>(open.beforeSlab.size());
        rec.beforeSize = static_cast<uint32_t>(encoded.size());
        if (!encoded.empty()) {
            const size_t oldSize = open.beforeSlab.size();
            open.beforeSlab.resize(oldSize + encoded.size());
            std::memcpy(open.beforeSlab.data() + oldSize, encoded.data(), encoded.size());
        }
    }

    open.changes.push_back(rec);
}

void TransactionCommit(DATASETTAB& tab) {
    OpenTransactionState& open = tab.undoLog.openTx;
    if (!open.active) return;

    if (open.changes.empty()) {
        open.Reset();
        return;
    }

    std::vector<std::byte> afterSlab;
    std::vector<uint8_t> encoded;
    for (OBJECT_CHANGE_RECORD& rec : open.changes) {
        const auto world = static_cast<TransactionWorld>(rec.world);
        const ObjectType objType = static_cast<ObjectType>(rec.objectType);
        ResolvedObject resolved = ResolveInWorld(tab, world, rec.objectId);
        if (!resolved || !resolved.object) {
#ifdef _DEBUG
            std::cout << "[undo][warn] tab " << tab.tabID
                      << ": TransactionCommit could not resolve object " << rec.objectId << "." << std::endl;
#endif
            continue;
        }
        META_DATA* obj = resolved.object;
        rec.containerMemoryId = obj->memoryIDContainer;
        rec.generatorIdAfter = obj->memoryIDGenerator;
        rec.guardVersion = obj->dataVersion;

        if (static_cast<TransactionOpType>(rec.operationType) == TransactionOpType::Update) {
            encoded.clear();
            if (!EncodeObjectPayload(objType, obj, encoded)) {
#ifdef _DEBUG
                std::cout << "[undo][warn] tab " << tab.tabID
                          << ": TransactionCommit failed to encode afterPayload for object "
                          << rec.objectId << "." << std::endl;
#endif
                continue;
            }
            rec.afterOffset = static_cast<uint32_t>(afterSlab.size());
            rec.afterSize = static_cast<uint32_t>(encoded.size());
            if (!encoded.empty()) {
                const size_t oldSize = afterSlab.size();
                afterSlab.resize(oldSize + encoded.size());
                std::memcpy(afterSlab.data() + oldSize, encoded.data(), encoded.size());
            }
        }
    }

    // Seal into at most 3 contiguous CRT heap allocations (Option M2).
    TRANSACTION_RECORD tx;
    tx.transactionSeq = tab.undoLog.nextTransactionSeq++;
    tx.commitTimeMs = GetTickCount64();
    tx.commandId = open.commandId;
    tx.transactionKind = open.transactionKind;

    tx.changeCount = static_cast<uint32_t>(open.changes.size());
    tx.changes = new OBJECT_CHANGE_RECORD[tx.changeCount];
    std::memcpy(tx.changes, open.changes.data(), tx.changeCount * sizeof(OBJECT_CHANGE_RECORD));

    if (!open.beforeSlab.empty()) {
        tx.beforeSlabBytes = static_cast<uint32_t>(open.beforeSlab.size());
        tx.beforeSlab = new std::byte[tx.beforeSlabBytes];
        std::memcpy(tx.beforeSlab, open.beforeSlab.data(), tx.beforeSlabBytes);
    }

    if (!afterSlab.empty()) {
        tx.afterSlabBytes = static_cast<uint32_t>(afterSlab.size());
        tx.afterSlab = new std::byte[tx.afterSlabBytes];
        std::memcpy(tx.afterSlab, afterSlab.data(), tx.afterSlabBytes);
    }

    open.Reset();
    tab.undoLog.PushCommittedTransaction(std::move(tx));
    RefreshUndoAtomics(tab);
}

void TransactionAbort(DATASETTAB& tab) {
    tab.undoLog.openTx.Reset();
}

bool ExecuteUndo(DATASETTAB& tab) {
    return ApplyTransaction(tab, true);
}

bool ExecuteRedo(DATASETTAB& tab) {
    return ApplyTransaction(tab, false);
}
