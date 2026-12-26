// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "DataStorageCodec.h"
#include "DataStorageProtoHelpers.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "DataStorage_FOLDER.pb.h"
#include "DataStorage_PAGE2D.pb.h"
#include "DataStorage_SCENE3D.pb.h"
#include "डेटा-सामान्य-2D.h"
#include "डेटा-सामान्य-3D.h"
#include "डेटा-पाइप.h"
#include "डेटा-संरचना.h"

namespace VishwakarmaStorageCodec {

namespace {

namespace pb = vishwakarma::storage;
using VishwakarmaStorage::ObjectType;

std::string FixedCStringToString(const char* value, size_t capacity) {
    if (!value || capacity == 0) return {};
    const void* terminator = std::memchr(value, '\0', capacity);
    const size_t length = terminator
        ? static_cast<const char*>(terminator) - value
        : capacity;
    return std::string(value, value + length);
}

void CopyStringToFixedCString(const std::string& value, char* target, size_t capacity) {
    if (!target || capacity == 0) return;
    std::memset(target, 0, capacity);
    const size_t copyLength = (std::min)(value.size(), capacity - 1);
    if (copyLength > 0) {
        std::memcpy(target, value.data(), copyLength);
    }
}

bool EncodeFolder(const FOLDER& object, std::vector<uint8_t>& payload, std::string* errorMessage) {
    pb::Folder message;
    message.set_name(FixedCStringToString(object.name, sizeof(object.name)));
    message.set_short_code(FixedCStringToString(object.shortCode, sizeof(object.shortCode)));
    message.set_previous_sequence_no(object.previousSequenceNo);
    message.set_next_sequence_no(object.nextSequenceNo);
    return SerializeMessage(message, payload, errorMessage);
}

bool EncodePage2D(const PAGE2D& object, std::vector<uint8_t>& payload, std::string* errorMessage) {
    pb::Page2D message;
    message.set_name(FixedCStringToString(object.name, sizeof(object.name)));
    message.set_width_mm(object.widthMM);
    message.set_height_mm(object.heightMM);
    message.set_previous_sequence_no(object.previousSequenceNo);
    message.set_next_sequence_no(object.nextSequenceNo);
    message.set_default_print_thickness(object.defaultPrintThickness);
    message.set_default_print_thickness_mode(object.defaultPrintThicknessMode);
    message.set_default_line_type(object.defaultLineType);
    message.set_default_color_rgba12(object.defaultColorRGBA12);
    message.set_active_layer_index(object.activeLayerIndex);
    return SerializeMessage(message, payload, errorMessage);
}

bool EncodeScene3D(const SCENE3D& object, std::vector<uint8_t>& payload, std::string* errorMessage) {
    pb::Scene3D message;
    message.set_name(FixedCStringToString(object.name, sizeof(object.name)));
    message.set_previous_sequence_no(object.previousSequenceNo);
    message.set_next_sequence_no(object.nextSequenceNo);
    return SerializeMessage(message, payload, errorMessage);
}

bool DecodeFolder(const std::vector<uint8_t>& payload, FOLDER& object) {
    pb::Folder message;
    if (!ParseMessage(payload, message)) return false;

    CopyStringToFixedCString(message.name(), object.name, sizeof(object.name));
    CopyStringToFixedCString(message.short_code(), object.shortCode, sizeof(object.shortCode));
    object.previousSequenceNo = message.previous_sequence_no();
    object.nextSequenceNo = message.next_sequence_no();
    return true;
}

bool DecodePage2D(const std::vector<uint8_t>& payload, PAGE2D& object) {
    pb::Page2D message;
    if (!ParseMessage(payload, message)) return false;

    CopyStringToFixedCString(message.name(), object.name, sizeof(object.name));
    object.widthMM = message.width_mm() > 0.0f ? message.width_mm() : 841.0f;
    object.heightMM = message.height_mm() > 0.0f ? message.height_mm() : 594.0f;
    object.previousSequenceNo = message.previous_sequence_no();
    object.nextSequenceNo = message.next_sequence_no();
    object.defaultPrintThickness = message.default_print_thickness() > 0.0f ? message.default_print_thickness() : 0.25f;
    object.defaultPrintThicknessMode = static_cast<uint8_t>(message.default_print_thickness_mode() <= 2u ? message.default_print_thickness_mode() : 2u);
    object.defaultLineType = static_cast<uint8_t>(message.default_line_type() <= 6u ? message.default_line_type() : 0u);
    object.defaultColorRGBA12 = message.default_color_rgba12() != 0 ? message.default_color_rgba12() : kCad2DDefaultColorRGBA12;
    object.activeLayerIndex = static_cast<uint16_t>(message.active_layer_index());
    return true;
}

bool DecodeScene3D(const std::vector<uint8_t>& payload, SCENE3D& object) {
    pb::Scene3D message;
    if (!ParseMessage(payload, message)) return false;

    CopyStringToFixedCString(message.name(), object.name, sizeof(object.name));
    object.previousSequenceNo = message.previous_sequence_no();
    object.nextSequenceNo = message.next_sequence_no();
    return true;
}

} // namespace

bool EncodeAsset2DInsert(const Cad2DAssetInsertRecordCPU& insert, uint64_t definitionId,
    std::vector<uint8_t>& payload, std::string* errorMessage) {
    return insert.encode(definitionId, payload, errorMessage);
}

bool DecodeAsset2DInsert(const std::vector<uint8_t>& payload, Cad2DAssetInsertRecordCPU& insert,
    uint64_t& outDefinitionId) {
    return insert.decode(payload, outDefinitionId);
}

bool EncodeObjectPayload(ObjectType objectType, const META_DATA* object,
    std::vector<uint8_t>& payload, std::string* errorMessage) {
    if (!object) {
        SetError(errorMessage, "Storage object has a null runtime pointer.");
        return false;
    }

    switch (objectType) {
    // 3D Geometry
    case ObjectType::Pyramid:
        return static_cast<const PYRAMID*>(object)->encode(payload, errorMessage);
    case ObjectType::Cuboid:
        return static_cast<const CUBOID*>(object)->encode(payload, errorMessage);
    case ObjectType::Cone:
        return static_cast<const CONE*>(object)->encode(payload, errorMessage);
    case ObjectType::Cylinder:
        return static_cast<const CYLINDER*>(object)->encode(payload, errorMessage);
    case ObjectType::Parallelepiped:
        return static_cast<const PARALLELEPIPED*>(object)->encode(payload, errorMessage);
    case ObjectType::Sphere:
        return static_cast<const SPHERE*>(object)->encode(payload, errorMessage);
    case ObjectType::FrustumOfPyramid:
        return static_cast<const FRUSTUM_OF_PYRAMID*>(object)->encode(payload, errorMessage);
    case ObjectType::FrustumOfCone:
        return static_cast<const FRUSTUM_OF_CONE*>(object)->encode(payload, errorMessage);
    case ObjectType::Pipe:
        return static_cast<const PIPE*>(object)->encode(payload, errorMessage);
    case ObjectType::Torus:
        return static_cast<const TORUS*>(object)->encode(payload, errorMessage);
    case ObjectType::Ellipsoid:
        return static_cast<const ELLIPSOID*>(object)->encode(payload, errorMessage);
    case ObjectType::Elbow:
        return static_cast<const ELBOW*>(object)->encode(payload, errorMessage);
    case ObjectType::Tee:
        return static_cast<const TEE*>(object)->encode(payload, errorMessage);
    case ObjectType::Flange:
        return static_cast<const FLANGE*>(object)->encode(payload, errorMessage);
    case ObjectType::LineMember:
        return static_cast<const LINE_MEMBER*>(object)->encode(payload, errorMessage);

    // Logical Containers
    case ObjectType::Folder:
        return EncodeFolder(*static_cast<const FOLDER*>(object), payload, errorMessage);
    case ObjectType::Page2D:
        return EncodePage2D(*static_cast<const PAGE2D*>(object), payload, errorMessage);
    case ObjectType::Scene3D:
        return EncodeScene3D(*static_cast<const SCENE3D*>(object), payload, errorMessage);

    // 2D Geometry & Assets (codecs live in डेटा-सामान्य-2D.cpp)
    case ObjectType::Line2D:
        return static_cast<const Cad2DLineRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::Polyline2D:
        return static_cast<const Cad2DPolylineRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::Polygon2D:
        return static_cast<const Cad2DPolygonRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::Circle2D:
        return static_cast<const Cad2DCircleRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::Ellipse2D:
        return static_cast<const Cad2DEllipseRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::Arc2D:
        return static_cast<const Cad2DArcRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::Rectangle2D:
        return static_cast<const Cad2DRectangleRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::Point2D:
        return static_cast<const Cad2DPointRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::Text2D:
        return static_cast<const Cad2DTextRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::Layer2D:
        return static_cast<const Cad2DLayerRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::Dimension2D:
        return static_cast<const Cad2DDimensionRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::Leader2D:
        return static_cast<const Cad2DLeaderRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::Hatch2D:
        return static_cast<const Cad2DHatchRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::Nurbs2D:
        return static_cast<const Cad2DNurbsRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::Grid2D:
        return static_cast<const Cad2DGridRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::RevCloud2D:
        return static_cast<const Cad2DRevCloudRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::Table2D:
        return static_cast<const Cad2DTableRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::Paragraph2D:
        return static_cast<const Cad2DParagraphRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::Array2D:
        return static_cast<const Cad2DArrayRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::Asset2DDefinition:
        return static_cast<const Cad2DAssetDefinitionRecordCPU*>(object)->encode(payload, errorMessage);
    case ObjectType::Asset2DInsert: {
        const auto& insert = *static_cast<const Cad2DAssetInsertRecordCPU*>(object);
        return insert.encode(insert.definitionObjectId, payload, errorMessage);
    }

    default:
        SetError(errorMessage, "Unsupported object type during encode.");
        return false;
    }
}

bool DecodeObjectPayload(ObjectType objectType, const std::vector<uint8_t>& payload,
    META_DATA* object, std::string* errorMessage) {
    if (!object) {
        SetError(errorMessage, "Target object has a null runtime pointer.");
        return false;
    }

    bool ok = false;
    switch (objectType) {
    // 3D Geometry
    case ObjectType::Pyramid:
        ok = static_cast<PYRAMID*>(object)->decode(payload);
        break;
    case ObjectType::Cuboid:
        ok = static_cast<CUBOID*>(object)->decode(payload);
        break;
    case ObjectType::Cone:
        ok = static_cast<CONE*>(object)->decode(payload);
        break;
    case ObjectType::Cylinder:
        ok = static_cast<CYLINDER*>(object)->decode(payload);
        break;
    case ObjectType::Parallelepiped:
        ok = static_cast<PARALLELEPIPED*>(object)->decode(payload);
        break;
    case ObjectType::Sphere:
        ok = static_cast<SPHERE*>(object)->decode(payload);
        break;
    case ObjectType::FrustumOfPyramid:
        ok = static_cast<FRUSTUM_OF_PYRAMID*>(object)->decode(payload);
        break;
    case ObjectType::FrustumOfCone:
        ok = static_cast<FRUSTUM_OF_CONE*>(object)->decode(payload);
        break;
    case ObjectType::Pipe:
        ok = static_cast<PIPE*>(object)->decode(payload);
        break;
    case ObjectType::Torus:
        ok = static_cast<TORUS*>(object)->decode(payload);
        break;
    case ObjectType::Ellipsoid:
        ok = static_cast<ELLIPSOID*>(object)->decode(payload);
        break;
    case ObjectType::Elbow:
        ok = static_cast<ELBOW*>(object)->decode(payload);
        break;
    case ObjectType::Tee:
        ok = static_cast<TEE*>(object)->decode(payload);
        break;
    case ObjectType::Flange:
        ok = static_cast<FLANGE*>(object)->decode(payload);
        break;
    case ObjectType::LineMember:
        ok = static_cast<LINE_MEMBER*>(object)->decode(payload);
        break;

    // Logical Containers
    case ObjectType::Folder:
        ok = DecodeFolder(payload, *static_cast<FOLDER*>(object));
        break;
    case ObjectType::Page2D:
        ok = DecodePage2D(payload, *static_cast<PAGE2D*>(object));
        break;
    case ObjectType::Scene3D:
        ok = DecodeScene3D(payload, *static_cast<SCENE3D*>(object));
        break;

    // 2D Geometry & Assets (codecs live in डेटा-सामान्य-2D.cpp)
    case ObjectType::Line2D:
        ok = static_cast<Cad2DLineRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::Polyline2D:
        ok = static_cast<Cad2DPolylineRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::Polygon2D:
        ok = static_cast<Cad2DPolygonRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::Circle2D:
        ok = static_cast<Cad2DCircleRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::Ellipse2D:
        ok = static_cast<Cad2DEllipseRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::Arc2D:
        ok = static_cast<Cad2DArcRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::Rectangle2D:
        ok = static_cast<Cad2DRectangleRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::Point2D:
        ok = static_cast<Cad2DPointRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::Text2D:
        ok = static_cast<Cad2DTextRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::Layer2D:
        ok = static_cast<Cad2DLayerRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::Dimension2D:
        ok = static_cast<Cad2DDimensionRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::Leader2D:
        ok = static_cast<Cad2DLeaderRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::Hatch2D:
        ok = static_cast<Cad2DHatchRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::Nurbs2D:
        ok = static_cast<Cad2DNurbsRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::Grid2D:
        ok = static_cast<Cad2DGridRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::RevCloud2D:
        ok = static_cast<Cad2DRevCloudRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::Table2D:
        ok = static_cast<Cad2DTableRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::Paragraph2D:
        ok = static_cast<Cad2DParagraphRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::Array2D:
        ok = static_cast<Cad2DArrayRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::Asset2DDefinition:
        ok = static_cast<Cad2DAssetDefinitionRecordCPU*>(object)->decode(payload);
        break;
    case ObjectType::Asset2DInsert: {
        auto& insert = *static_cast<Cad2DAssetInsertRecordCPU*>(object);
        uint64_t defId = 0;
        ok = insert.decode(payload, defId);
        if (ok) insert.definitionObjectId = defId;
        break;
    }

    default:
        SetError(errorMessage, "Unsupported object type during decode.");
        return false;
    }

    if (!ok) {
        SetError(errorMessage, "Could not decode protobuf payload.");
    }
    return ok;
}

} // namespace VishwakarmaStorageCodec
