// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// Unified Protobuf Encode / Decode dispatcher across all 3D geometry, 2D records, and Logical
// containers (undo-redo.md Phase 0). Shared by DataStorage (.yyy save/load) and TransactionLog
// (undo/redo payload capture & restore) so one canonical byte format serves both.
//
// Boundary rule: memoryIDContainer and memoryIDGenerator are NOT encoded in the protobuf payload
// (in .yyy they live in object_store columns; in undo/redo OBJECT_CHANGE_RECORD tracks
// generatorIdBefore / generatorIdAfter explicitly).

#include <cstdint>
#include <string>
#include <vector>

#include "CommonNamedNumbers.h"

struct META_DATA;
struct Cad2DAssetInsertRecordCPU;

namespace VishwakarmaStorageCodec {

uint32_t ClampedPolygonLineSegmentCount(uint32_t lineSegmentCount);

// Encode any live 3D, 2D, or Logical META_DATA object into its canonical Protobuf payload.
// For Asset2DInsert this writes insert.definitionObjectId (suitable for in-RAM undo/redo);
// .yyy persistence calls EncodeAsset2DInsert below with the translated definitionPersistedId.
bool EncodeObjectPayload(VishwakarmaStorage::ObjectType objectType, const META_DATA* object,
    std::vector<uint8_t>& payload, std::string* errorMessage = nullptr);

// Decode a canonical Protobuf payload into an already-allocated META_DATA object in place.
// Does NOT modify META_DATA identity/lifecycle fields (memoryID, persistedId, memoryIDContainer,
// memoryIDGenerator, dataVersion, isDeleted). For Asset2DInsert this restores definitionObjectId;
// .yyy loading calls DecodeAsset2DInsert below to read definitionPersistedId for translation.
bool DecodeObjectPayload(VishwakarmaStorage::ObjectType objectType,
    const std::vector<uint8_t>& payload, META_DATA* object, std::string* errorMessage = nullptr);

// Explicit Asset2DInsert persistence helpers (definitionId is definitionPersistedId on disk).
bool EncodeAsset2DInsert(const Cad2DAssetInsertRecordCPU& insert, uint64_t definitionId,
    std::vector<uint8_t>& payload, std::string* errorMessage = nullptr);
bool DecodeAsset2DInsert(const std::vector<uint8_t>& payload, Cad2DAssetInsertRecordCPU& insert,
    uint64_t& outDefinitionId);

} // namespace VishwakarmaStorageCodec
