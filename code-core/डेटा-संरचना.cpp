// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

// Protobuf encode()/decode() members for the structural shapes declared in डेटा-संरचना.h
// (LINE_MEMBER). Split out of DataStorage.cpp so each shape's serialization sits beside its struct
// and geometry. Bodies are unchanged from the former EncodeLineMember/DecodeLineMember free
// functions; only the addressing moved from `object.field` to direct members. Shared proto helpers
// live in DataStorageProtoHelpers.h. The stub structs (STRUCTURAL_CURVED_MEMBER /
// STRUCTURAL_POLY_MEMBER) are not wired into storage and have no codec.

// Include डेटा.h first so <math.h> is pulled in (via DirectXMath) before डेटा-सामान्य-3D.h (pulled in
// by डेटा-संरचना.h) defines _USE_MATH_DEFINES and its own constexpr M_PI — matches the working order
// in DataStorage.cpp / विश्वकर्मा.cpp / डेटा-सामान्य-3D.cpp / डेटा-पाइप.cpp.
#include "डेटा.h"
#include "डेटा-संरचना.h"

#include "DataStorageProtoHelpers.h"
#include "PropertyPane.h"

#include <iterator>

#include "DataStorage_LINE_MEMBER.pb.h"

// protobuf's runtime headers occupy the GLOBAL namespace `pb` (extension_set.h), so the storage
// namespace is aliased under a distinct name here. DataStorage.cpp can use plain `pb` only because
// its alias lives inside an anonymous namespace that shadows protobuf's global one.
namespace pbv = vishwakarma::storage;
using namespace VishwakarmaStorageCodec;

bool LINE_MEMBER::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::LineMember message;
    WritePoint3(message.mutable_point1(), point1);
    WritePoint3(message.mutable_point2(), point2);
    message.set_profile_id(profileId);
    WriteColor4(message.mutable_color_main(), colorMain);
    WriteColor4(message.mutable_color_inner(), colorInner);
    WriteColor4(message.mutable_color_cap(), colorCap);
    message.set_user_parameter1(userParameter1);
    message.set_user_parameter2(userParameter2);
    if (!placement.IsIdentity()) WritePlacement(message.mutable_placement(), placement);
    return SerializeMessage(message, payload, errorMessage);
}

bool LINE_MEMBER::decode(const std::vector<uint8_t>& payload) {
    pbv::LineMember message;
    if (!ParseMessage(payload, message)) return false;

    point1 = message.has_point1() ? ReadPoint3(message.point1()) : XMFLOAT3{};
    point2 = message.has_point2() ? ReadPoint3(message.point2()) : XMFLOAT3{};
    profileId = message.profile_id();
    colorMain = message.has_color_main() ? ReadColor4(message.color_main()) : DefaultColor4();
    colorInner = message.has_color_inner() ? ReadColor4(message.color_inner()) : DefaultColor4();
    colorCap = message.has_color_cap() ? ReadColor4(message.color_cap()) : DefaultColor4();
    userParameter1 = message.user_parameter1(); // proto3 default 0 = catalog defaults (v1 files).
    userParameter2 = message.user_parameter2();
    placement = message.has_placement() ? ReadPlacement(message.placement()) : Placement3D{};
    return true;
}

// --------------------------- Properties Pane Table ----------------------------

namespace {

using VishwakarmaStorage::ObjectType;

// LINE_MEMBER: P1 X/Y/Z, P2 X/Y/Z (meters), Parameter 1/2 (parametric section dims,
// millimeters; 0 = the catalog row's defaults, so zero stays editable-legal).
const PropertyFieldDescriptor kLineMemberFields[] = {
    { PropertyID::Point1X, UITextID::PropPoint1X, [](const META_DATA* o) -> double { return static_cast<const LINE_MEMBER*>(o)->point1.x; },
        [](META_DATA* o, double v) { static_cast<LINE_MEMBER*>(o)->point1.x = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point1Y, UITextID::PropPoint1Y, [](const META_DATA* o) -> double { return static_cast<const LINE_MEMBER*>(o)->point1.y; },
        [](META_DATA* o, double v) { static_cast<LINE_MEMBER*>(o)->point1.y = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point1Z, UITextID::PropPoint1Z, [](const META_DATA* o) -> double { return static_cast<const LINE_MEMBER*>(o)->point1.z; },
        [](META_DATA* o, double v) { static_cast<LINE_MEMBER*>(o)->point1.z = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point2X, UITextID::PropPoint2X, [](const META_DATA* o) -> double { return static_cast<const LINE_MEMBER*>(o)->point2.x; },
        [](META_DATA* o, double v) { static_cast<LINE_MEMBER*>(o)->point2.x = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point2Y, UITextID::PropPoint2Y, [](const META_DATA* o) -> double { return static_cast<const LINE_MEMBER*>(o)->point2.y; },
        [](META_DATA* o, double v) { static_cast<LINE_MEMBER*>(o)->point2.y = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point2Z, UITextID::PropPoint2Z, [](const META_DATA* o) -> double { return static_cast<const LINE_MEMBER*>(o)->point2.z; },
        [](META_DATA* o, double v) { static_cast<LINE_MEMBER*>(o)->point2.z = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::SectionParameter1, UITextID::PropParameter1, [](const META_DATA* o) -> double { return static_cast<const LINE_MEMBER*>(o)->userParameter1; },
        [](META_DATA* o, double v) { static_cast<LINE_MEMBER*>(o)->userParameter1 = static_cast<float>(v); }, PropertyFieldKind::Float, 0.0, kNoMaxLimit },
    { PropertyID::SectionParameter2, UITextID::PropParameter2, [](const META_DATA* o) -> double { return static_cast<const LINE_MEMBER*>(o)->userParameter2; },
        [](META_DATA* o, double v) { static_cast<LINE_MEMBER*>(o)->userParameter2 = static_cast<float>(v); }, PropertyFieldKind::Float, 0.0, kNoMaxLimit },
    { PropertyID::ProfileId, UITextID::PropProfileId, [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const LINE_MEMBER*>(o)->profileId); },
        nullptr, PropertyFieldKind::Uint, 0.0, kNoMaxLimit },
};

bool CrossLineMember(const double* values, uint8_t count, uint8_t editIndex, double newValue) {
    double f[kMaxPropertyFieldsPerType];
    for (uint8_t i = 0; i < count && i < kMaxPropertyFieldsPerType; ++i) f[i] = values[i];
    if (editIndex < count && editIndex < kMaxPropertyFieldsPerType) f[editIndex] = newValue;
    return !(f[0] == f[3] && f[1] == f[4] && f[2] == f[5]);
}

} // namespace

extern const PropertyTypeDescriptor kLineMemberPropertyTable = {
    ObjectType::LineMember, kLineMemberFields, static_cast<uint8_t>(std::size(kLineMemberFields)), CrossLineMember, { 0, 3 }, 2
};
