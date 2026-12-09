// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// Per-tab, RAM-only local transaction log & Undo/Redo engine (website/content/software/undo-redo.md).
//
// Locked design invariants:
// - Option M2: Each TRANSACTION_RECORD owns at most 3 contiguous CRT heap buffers (changes[],
//   beforeSlab[], afterSlab[]), explicitly OUT of the RAM arena so eviction, redo-branch discard,
//   and tab close immediately reclaim memory via delete[].
// - Action memory profiles: insert (1) and soft_delete (4) store 0 payload bytes (relying on
//   META_DATA::isDeleted in place); only update (2) stores before/after Protobuf slabs plus
//   generatorIdBefore/After.
// - RAM-governed growable ring: initial capacity MV_UNDO_INITIAL_RING_CAPACITY (64, power of 2),
//   doubled on demand on the owning engineering thread; eviction is governed by undoTotalHeapBytes
//   (counting both changes[] metadata and payload slabs) against undoRamBudgetBytes =
//   clamp(10% of physical RAM, 256 MB, 2 GB).
// - Option N2: outboxQueue is a separate collaboration queue pointer, always nullptr in local/solo
//   mode (Phases 0-6). Local undoRing always evicts freely.
// - Threading: owned solely by the tab's engineering thread (lock-free). UI reads only canUndo,
//   canRedo, and sessionEditable atomics on DATASETTAB.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

#include "CommonNamedNumbers.h"
#include "ConstantsApplication.h"

struct DATASETTAB;
enum class Commands : uint32_t;

// Forward declaration for future collaboration outbox (Option N2, Phase 7). Always nullptr in Phases 0-6.
struct NetworkOutboxQueue;

enum class TransactionOpType : uint8_t {
    Insert     = 1, // storage.md §14.8
    Update     = 2,
    SoftDelete = 4
};

enum class TransactionWorld : uint8_t {
    World3D = 0,
    World2D = 1,
    Logical = 2
};

enum class TransactionKind : uint16_t {
    UserEdit       = 1, // storage.md §14.7
    AutoSaveCommit = 2,
    Import         = 3,
    Delete         = 5
};

// One entry per changed object within a transaction (64 bytes = 1 cache line, trivially copyable).
struct OBJECT_CHANGE_RECORD {
    uint64_t objectId = 0;           // memoryID (never reassigned across undo/redo).
    uint64_t containerMemoryId = 0;  // memoryIDContainer (0 for Asset2DDefinition / root logicals).
    uint64_t generatorIdBefore = 0;  // memoryIDGenerator before the edit (parent_id_before).
    uint64_t generatorIdAfter = 0;   // memoryIDGenerator after the edit  (parent_id_after).
    uint64_t guardVersion = 0;       // dataVersion required by next traversal; re-stamped on apply.

    // Byte offsets & lengths into TRANSACTION_RECORD::beforeSlab / afterSlab (Option M2).
    // All zero for Insert (1) and SoftDelete (4).
    uint32_t beforeOffset = 0;
    uint32_t beforeSize = 0;
    uint32_t afterOffset = 0;
    uint32_t afterSize = 0;

    uint16_t objectType = 0;         // VishwakarmaStorage::ObjectType for Encode/Decode dispatch.
    uint8_t  operationType = 0;      // TransactionOpType: 1=insert 2=update 4=soft_delete.
    uint8_t  world = 0;              // TransactionWorld: 0=3D 1=2D 2=Logical.
    uint32_t reserved = 0;           // Explicit zero padding to 64-byte cache-line size.
};
static_assert(sizeof(OBJECT_CHANGE_RECORD) == 64, "OBJECT_CHANGE_RECORD must stay 64 bytes (1 cache line).");
static_assert(std::is_trivially_copyable_v<OBJECT_CHANGE_RECORD>, "OBJECT_CHANGE_RECORD must be trivially copyable.");

// One entry per user gesture (at most 3 contiguous CRT heap buffers total).
struct TRANSACTION_RECORD {
    uint64_t transactionSeq = 0;     // Provisional, tab-local, monotonic correlation handle.
    uint64_t commitTimeMs = 0;       // GetTickCount64(). Display/diagnostics only, never ordering.
    uint32_t commandId = 0;          // Commands:: enum value, for "Undo Move" / diagnostics.
    uint16_t transactionKind = 1;    // TransactionKind (storage.md §14.7).
    uint16_t reserved = 0;

    OBJECT_CHANGE_RECORD* changes = nullptr; // Contiguous heap array (alloc #1).
    std::byte* beforeSlab = nullptr;         // Packed before-protobuf bytes for updates (alloc #2).
    std::byte* afterSlab = nullptr;          // Packed after-protobuf bytes for updates  (alloc #3).
    uint32_t changeCount = 0;
    uint32_t beforeSlabBytes = 0;
    uint32_t afterSlabBytes = 0;

    TRANSACTION_RECORD() = default;
    TRANSACTION_RECORD(const TRANSACTION_RECORD&) = delete;
    TRANSACTION_RECORD& operator=(const TRANSACTION_RECORD&) = delete;

    TRANSACTION_RECORD(TRANSACTION_RECORD&& other) noexcept {
        MoveFrom(std::move(other));
    }

    TRANSACTION_RECORD& operator=(TRANSACTION_RECORD&& other) noexcept {
        if (this != &other) {
            Release();
            MoveFrom(std::move(other));
        }
        return *this;
    }

    ~TRANSACTION_RECORD() {
        Release();
    }

    uint64_t TotalHeapBytes() const {
        return static_cast<uint64_t>(changeCount) * sizeof(OBJECT_CHANGE_RECORD)
             + static_cast<uint64_t>(beforeSlabBytes)
             + static_cast<uint64_t>(afterSlabBytes);
    }

    void Release() {
        delete[] changes;
        delete[] beforeSlab;
        delete[] afterSlab;
        changes = nullptr;
        beforeSlab = nullptr;
        afterSlab = nullptr;
        changeCount = 0;
        beforeSlabBytes = 0;
        afterSlabBytes = 0;
        transactionSeq = 0;
        commitTimeMs = 0;
        commandId = 0;
        transactionKind = 1;
    }

private:
    void MoveFrom(TRANSACTION_RECORD&& other) noexcept {
        transactionSeq = other.transactionSeq;
        commitTimeMs = other.commitTimeMs;
        commandId = other.commandId;
        transactionKind = other.transactionKind;
        reserved = other.reserved;
        changes = other.changes;
        beforeSlab = other.beforeSlab;
        afterSlab = other.afterSlab;
        changeCount = other.changeCount;
        beforeSlabBytes = other.beforeSlabBytes;
        afterSlabBytes = other.afterSlabBytes;

        other.changes = nullptr;
        other.beforeSlab = nullptr;
        other.afterSlab = nullptr;
        other.changeCount = 0;
        other.beforeSlabBytes = 0;
        other.afterSlabBytes = 0;
        other.transactionSeq = 0;
    }
};

// Staging buffer held while a transaction is open on the engineering thread.
struct OpenTransactionState {
    bool active = false;
    uint32_t commandId = 0;
    uint16_t transactionKind = 1;
    std::vector<OBJECT_CHANGE_RECORD> changes;
    std::vector<std::byte> beforeSlab;
    std::unordered_set<uint64_t> recordedObjectIds;

    void Reset() {
        active = false;
        commandId = 0;
        transactionKind = 1;
        changes.clear();
        beforeSlab.clear();
        recordedObjectIds.clear();
    }

    void ReleaseMemory() {
        Reset();
        std::vector<OBJECT_CHANGE_RECORD>().swap(changes);
        std::vector<std::byte>().swap(beforeSlab);
        std::unordered_set<uint64_t>().swap(recordedObjectIds);
    }
};

// Pure per-tab transaction ring state (owned solely by the tab's engineering thread; lock-free).
struct TransactionLogState {
    TRANSACTION_RECORD* undoRing = nullptr;
    uint32_t undoRingCapacity = 0;      // Always 0 or a power of 2 (64, 128, 256, ...).
    uint32_t undoRingHead = 0;          // Next slot to write (physical slot = index & (cap - 1)).
    uint32_t undoRingCount = 0;         // Live entries in ring (<= undoRingCapacity).
    uint32_t undoCursor = 0;            // Undone entries counted back from head (<= undoRingCount).
    uint64_t undoTotalHeapBytes = 0;    // Exact sum of TotalHeapBytes() across all live ring slots.
    uint64_t undoRamBudgetBytes = MV_UNDO_RAM_BUDGET_MIN_BYTES;
    uint64_t nextTransactionSeq = 1;    // Monotonic per-tab sequence handle.

    // Separate collaboration outbox (Option N2). Always nullptr in solo/local mode.
    NetworkOutboxQueue* outboxQueue = nullptr;

    OpenTransactionState openTx;

    TransactionLogState() = default;
    TransactionLogState(const TransactionLogState&) = delete;
    TransactionLogState& operator=(const TransactionLogState&) = delete;

    TransactionLogState(TransactionLogState&& other) noexcept {
        MoveFrom(std::move(other));
    }

    TransactionLogState& operator=(TransactionLogState&& other) noexcept {
        if (this != &other) {
            Clear();
            MoveFrom(std::move(other));
        }
        return *this;
    }

    ~TransactionLogState() {
        Clear();
    }

    void InitBudget(uint64_t budgetBytes) {
        undoRamBudgetBytes = budgetBytes > 0 ? budgetBytes : MV_UNDO_RAM_BUDGET_MIN_BYTES;
    }

    bool CanUndo() const {
        return undoRingCount > undoCursor;
    }

    bool CanRedo() const {
        return undoCursor > 0;
    }

    uint32_t UndoableCount() const {
        return undoRingCount - undoCursor;
    }

    uint32_t RedoableCount() const {
        return undoCursor;
    }

    // Returns the next transaction to undo (head - cursor - 1), or nullptr if none.
    TRANSACTION_RECORD* PeekUndo() {
        if (!CanUndo() || !undoRing || undoRingCapacity == 0) return nullptr;
        const uint32_t logicalIdx = undoRingHead - undoCursor - 1;
        return &undoRing[logicalIdx & (undoRingCapacity - 1)];
    }

    // Returns the next transaction to redo (head - cursor), or nullptr if none.
    TRANSACTION_RECORD* PeekRedo() {
        if (!CanRedo() || !undoRing || undoRingCapacity == 0) return nullptr;
        const uint32_t logicalIdx = undoRingHead - undoCursor;
        return &undoRing[logicalIdx & (undoRingCapacity - 1)];
    }

    void StepUndoCursor() {
        if (CanUndo()) ++undoCursor;
    }

    void StepRedoCursor() {
        if (CanRedo()) --undoCursor;
    }

    // Commits a fully populated transaction into the ring:
    // 1. Discards any redo branch [head - cursor, head).
    // 2. Evicts oldest entries until (undoTotalHeapBytes + newBytes <= undoRamBudgetBytes) or empty
    //    (so an oversized single transaction still commits as the sole reachable undo step).
    // 3. Allocates / doubles the ring slot table if undoRingCount == undoRingCapacity.
    // 4. Writes tx at head and updates counters.
    void PushCommittedTransaction(TRANSACTION_RECORD&& tx) {
        DiscardRedoBranch();

        const uint64_t incomingBytes = tx.TotalHeapBytes();
        while (undoRingCount > 0 && (undoTotalHeapBytes + incomingBytes) > undoRamBudgetBytes) {
            EvictOldest();
        }

        if (undoRingCount == undoRingCapacity) {
            GrowRing();
        }

        const uint32_t slot = undoRingHead & (undoRingCapacity - 1);
        undoRing[slot] = std::move(tx);
        ++undoRingHead;
        ++undoRingCount;
        undoTotalHeapBytes += incomingBytes;
    }

    void Clear() {
        openTx.ReleaseMemory();
        if (undoRing) {
            for (uint32_t i = 0; i < undoRingCount; ++i) {
                const uint32_t slot = (undoRingHead - undoRingCount + i) & (undoRingCapacity - 1);
                undoRing[slot].Release();
            }
            delete[] undoRing;
            undoRing = nullptr;
        }
        undoRingCapacity = 0;
        undoRingHead = 0;
        undoRingCount = 0;
        undoCursor = 0;
        undoTotalHeapBytes = 0;
    }

private:
    void DiscardRedoBranch() {
        if (undoCursor == 0 || !undoRing || undoRingCapacity == 0) return;
        for (uint32_t i = 0; i < undoCursor; ++i) {
            const uint32_t slot = (undoRingHead - undoCursor + i) & (undoRingCapacity - 1);
            const uint64_t bytes = undoRing[slot].TotalHeapBytes();
            undoTotalHeapBytes = (undoTotalHeapBytes >= bytes) ? (undoTotalHeapBytes - bytes) : 0;
            undoRing[slot].Release();
        }
        undoRingHead -= undoCursor;
        undoRingCount -= undoCursor;
        undoCursor = 0;
    }

    void EvictOldest() {
        if (undoRingCount == 0 || !undoRing || undoRingCapacity == 0) return;
        const uint32_t tailSlot = (undoRingHead - undoRingCount) & (undoRingCapacity - 1);
        const uint64_t bytes = undoRing[tailSlot].TotalHeapBytes();
        undoTotalHeapBytes = (undoTotalHeapBytes >= bytes) ? (undoTotalHeapBytes - bytes) : 0;
        undoRing[tailSlot].Release();
        --undoRingCount;
        if (undoCursor > undoRingCount) undoCursor = undoRingCount;
    }

    void GrowRing() {
        const uint32_t newCap = (undoRingCapacity == 0)
            ? MV_UNDO_INITIAL_RING_CAPACITY
            : (undoRingCapacity * 2);
        auto* newRing = new TRANSACTION_RECORD[newCap];
        if (undoRing && undoRingCapacity > 0) {
            const uint32_t oldMask = undoRingCapacity - 1;
            const uint32_t tailLogical = undoRingHead - undoRingCount;
            for (uint32_t i = 0; i < undoRingCount; ++i) {
                newRing[i] = std::move(undoRing[(tailLogical + i) & oldMask]);
            }
            delete[] undoRing;
        }
        undoRing = newRing;
        undoRingCapacity = newCap;
        undoRingHead = undoRingCount; // Logical entries now sit cleanly at [0, undoRingCount).
    }

    void MoveFrom(TransactionLogState&& other) noexcept {
        undoRing = other.undoRing;
        undoRingCapacity = other.undoRingCapacity;
        undoRingHead = other.undoRingHead;
        undoRingCount = other.undoRingCount;
        undoCursor = other.undoCursor;
        undoTotalHeapBytes = other.undoTotalHeapBytes;
        undoRamBudgetBytes = other.undoRamBudgetBytes;
        nextTransactionSeq = other.nextTransactionSeq;
        outboxQueue = other.outboxQueue;
        openTx = std::move(other.openTx);

        other.undoRing = nullptr;
        other.undoRingCapacity = 0;
        other.undoRingHead = 0;
        other.undoRingCount = 0;
        other.undoCursor = 0;
        other.undoTotalHeapBytes = 0;
        other.outboxQueue = nullptr;
    }
};

// Computes clamp(10% of total physical RAM, 256 MB, 2 GB) via GlobalMemoryStatusEx.
uint64_t ComputeDefaultUndoRamBudgetBytes();

// Engineering-thread chokepoint & execution API (all run strictly on the tab's engineering thread).
void InitTransactionLogForTab(DATASETTAB& tab);
void ClearTransactionLog(DATASETTAB& tab);
void RefreshUndoAtomics(DATASETTAB& tab);

void TransactionBegin(DATASETTAB& tab, Commands commandId,
    TransactionKind transactionKind = TransactionKind::UserEdit);
void RecordObjectChange(DATASETTAB& tab, uint64_t objectId, TransactionOpType operationType,
    VishwakarmaStorage::ObjectType objectType);
void TransactionCommit(DATASETTAB& tab);
void TransactionAbort(DATASETTAB& tab);

bool ExecuteUndo(DATASETTAB& tab);
bool ExecuteRedo(DATASETTAB& tab);
