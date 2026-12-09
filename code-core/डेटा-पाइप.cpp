// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

// Protobuf encode()/decode() members for the piping shapes declared in डेटा-पाइप.h (ELBOW, TEE,
// FLANGE). Split out of DataStorage.cpp so each shape's serialization sits beside its struct and
// geometry. Bodies are unchanged from the former EncodeXxx/DecodeXxx free functions; only the
// addressing moved from `object.field` to direct members. Shared proto helpers live in
// DataStorageProtoHelpers.h. The stub piping structs (PIPE_SPOOL/T_Y/REDUCER/VALVE/PIPELINE) are
// not wired into storage and have no codec.

// Include डेटा.h first so <math.h> is pulled in (via DirectXMath) before डेटा-सामान्य-3D.h (pulled in
// by डेटा-पाइप.h) defines _USE_MATH_DEFINES and its own constexpr M_PI — matches the working order
// in DataStorage.cpp / विश्वकर्मा.cpp / डेटा-सामान्य-3D.cpp.
#include "डेटा.h"
#include "डेटा-पाइप.h"

#include "DataStorageProtoHelpers.h"
#include "PropertyPane.h"

#include <iterator>

#include "DataStorage_ELBOW.pb.h"
#include "DataStorage_FLANGE.pb.h"
#include "DataStorage_TEE.pb.h"

// protobuf's runtime headers occupy the GLOBAL namespace `pb` (extension_set.h), so the storage
// namespace is aliased under a distinct name here. DataStorage.cpp can use plain `pb` only because
// its alias lives inside an anonymous namespace that shadows protobuf's global one.
namespace pbv = vishwakarma::storage;
using namespace VishwakarmaStorageCodec;

// ---------------------------------- encode() ----------------------------------

bool ELBOW::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Elbow message;
    WritePoint3(message.mutable_center(), center);
    message.set_bend_radius(bendRadius);
    message.set_outside_diameter(outsideDiameter);
    message.set_inside_diameter(insideDiameter);
    message.set_sweep_angle_radians(sweepAngleRadians);
    WriteColor4(message.mutable_color_outer(), colorOuter);
    WriteColor4(message.mutable_color_inner(), colorInner);
    WriteColor4(message.mutable_color_cap(), colorCap);
    if (!placement.IsIdentity()) WritePlacement(message.mutable_placement(), placement);
    return SerializeMessage(message, payload, errorMessage);
}

bool TEE::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Tee message;
    WritePoint3(message.mutable_center1(), center1);
    WritePoint3(message.mutable_center2(), center2);
    message.set_main_outside_diameter(mainOutsideDiameter);
    message.set_main_inside_diameter(mainInsideDiameter);
    message.set_branch_angle_degrees(branchAngleDegrees);
    message.set_branch_length(branchLength);
    message.set_branch_outside_diameter(branchOutsideDiameter);
    message.set_branch_inside_diameter(branchInsideDiameter);
    WriteColor4(message.mutable_color_outer(), colorOuter);
    WriteColor4(message.mutable_color_inner(), colorInner);
    WriteColor4(message.mutable_color_cap(), colorCap);
    if (!placement.IsIdentity()) WritePlacement(message.mutable_placement(), placement);
    return SerializeMessage(message, payload, errorMessage);
}

bool FLANGE::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Flange message;
    WritePoint3(message.mutable_center1(), center1);
    WritePoint3(message.mutable_center2(), center2);
    message.set_flange_outer_diameter(flangeOuterDiameter);
    message.set_bore_diameter(boreDiameter);
    message.set_raised_face_diameter(raisedFaceDiameter);
    message.set_raised_face_projection(raisedFaceProjection);
    WriteColor4(message.mutable_color_face(), colorFace);
    WriteColor4(message.mutable_color_rim(), colorRim);
    WriteColor4(message.mutable_color_bore(), colorBore);
    if (!placement.IsIdentity()) WritePlacement(message.mutable_placement(), placement);
    return SerializeMessage(message, payload, errorMessage);
}

// ---------------------------------- decode() ----------------------------------

bool ELBOW::decode(const std::vector<uint8_t>& payload) {
    pbv::Elbow message;
    if (!ParseMessage(payload, message)) return false;

    center = message.has_center() ? ReadPoint3(message.center()) : XMFLOAT3{};
    bendRadius = message.bend_radius();
    outsideDiameter = message.outside_diameter();
    insideDiameter = message.inside_diameter();
    sweepAngleRadians = message.sweep_angle_radians();
    colorOuter = message.has_color_outer() ? ReadColor4(message.color_outer()) : DefaultColor4();
    colorInner = message.has_color_inner() ? ReadColor4(message.color_inner()) : DefaultColor4();
    colorCap = message.has_color_cap() ? ReadColor4(message.color_cap()) : DefaultColor4();
    placement = message.has_placement() ? ReadPlacement(message.placement()) : Placement3D{};
    return true;
}

bool TEE::decode(const std::vector<uint8_t>& payload) {
    pbv::Tee message;
    if (!ParseMessage(payload, message)) return false;

    center1 = message.has_center1() ? ReadPoint3(message.center1()) : XMFLOAT3{};
    center2 = message.has_center2() ? ReadPoint3(message.center2()) : XMFLOAT3{};
    mainOutsideDiameter = message.main_outside_diameter();
    mainInsideDiameter = message.main_inside_diameter();
    branchAngleDegrees = message.branch_angle_degrees();
    branchLength = message.branch_length();
    branchOutsideDiameter = message.branch_outside_diameter();
    branchInsideDiameter = message.branch_inside_diameter();
    colorOuter = message.has_color_outer() ? ReadColor4(message.color_outer()) : DefaultColor4();
    colorInner = message.has_color_inner() ? ReadColor4(message.color_inner()) : DefaultColor4();
    colorCap = message.has_color_cap() ? ReadColor4(message.color_cap()) : DefaultColor4();
    placement = message.has_placement() ? ReadPlacement(message.placement()) : Placement3D{};
    return true;
}

bool FLANGE::decode(const std::vector<uint8_t>& payload) {
    pbv::Flange message;
    if (!ParseMessage(payload, message)) return false;

    center1 = message.has_center1() ? ReadPoint3(message.center1()) : XMFLOAT3{};
    center2 = message.has_center2() ? ReadPoint3(message.center2()) : XMFLOAT3{};
    flangeOuterDiameter = message.flange_outer_diameter();
    boreDiameter = message.bore_diameter();
    raisedFaceDiameter = message.raised_face_diameter();
    raisedFaceProjection = message.raised_face_projection();
    colorFace = message.has_color_face() ? ReadColor4(message.color_face()) : DefaultColor4();
    colorRim = message.has_color_rim() ? ReadColor4(message.color_rim()) : DefaultColor4();
    colorBore = message.has_color_bore() ? ReadColor4(message.color_bore()) : DefaultColor4();
    placement = message.has_placement() ? ReadPlacement(message.placement()) : Placement3D{};
    return true;
}

// --------------------------- Properties Pane Tables ---------------------------

namespace {

using VishwakarmaStorage::ObjectType;

void CopyPipeWithEdit(double* dst, const double* src, uint8_t count, uint8_t editIndex, double newValue) {
    for (uint8_t i = 0; i < count && i < kMaxPropertyFieldsPerType; ++i) dst[i] = src[i];
    if (editIndex < count && editIndex < kMaxPropertyFieldsPerType) dst[editIndex] = newValue;
}

bool PipePointsDistinct(const double* v, int a, int b) {
    return !(v[a] == v[b] && v[a + 1] == v[b + 1] && v[a + 2] == v[b + 2]);
}

// ELBOW: Center X/Y/Z, Bend Radius, OD, ID, Sweep Angle (deg).
const PropertyFieldDescriptor kElbowFields[] = {
    { PropertyID::CenterX, UITextID::PropCenterX,
        [](const META_DATA* o) -> double { return static_cast<const ELBOW*>(o)->center.x; },
        [](META_DATA* o, double v) { static_cast<ELBOW*>(o)->center.x = static_cast<float>(v); },
        PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterY, UITextID::PropCenterY,
        [](const META_DATA* o) -> double { return static_cast<const ELBOW*>(o)->center.y; },
        [](META_DATA* o, double v) { static_cast<ELBOW*>(o)->center.y = static_cast<float>(v); },
        PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterZ, UITextID::PropCenterZ,
        [](const META_DATA* o) -> double { return static_cast<const ELBOW*>(o)->center.z; },
        [](META_DATA* o, double v) { static_cast<ELBOW*>(o)->center.z = static_cast<float>(v); },
        PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::BendRadius, UITextID::PropBendRadius,
        [](const META_DATA* o) -> double { return static_cast<const ELBOW*>(o)->bendRadius; },
        [](META_DATA* o, double v) { static_cast<ELBOW*>(o)->bendRadius = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::OutsideDiameter, UITextID::PropOutsideDiameter,
        [](const META_DATA* o) -> double { return static_cast<const ELBOW*>(o)->outsideDiameter; },
        [](META_DATA* o, double v) { static_cast<ELBOW*>(o)->outsideDiameter = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::InsideDiameter, UITextID::PropInsideDiameter,
        [](const META_DATA* o) -> double { return static_cast<const ELBOW*>(o)->insideDiameter; },
        [](META_DATA* o, double v) { static_cast<ELBOW*>(o)->insideDiameter = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::SweepAngle, UITextID::PropSweepAngle,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const ELBOW*>(o)->sweepAngleRadians) * (180.0 / M_PI); },
        [](META_DATA* o, double v) { static_cast<ELBOW*>(o)->sweepAngleRadians = static_cast<float>(v * (M_PI / 180.0)); },
        PropertyFieldKind::Float, 1.0, 360.0 },
};

bool CrossElbow(const double* values, uint8_t count, uint8_t editIndex, double newValue) {
    double f[kMaxPropertyFieldsPerType];
    CopyPipeWithEdit(f, values, count, editIndex, newValue);
    return f[5] < f[4] && (f[4] * 0.5) < f[3]; // ID < OD and pipe outer radius < bend radius.
}

// TEE: P1/P2, Main OD/ID, Branch Angle/Length/OD/ID.
const PropertyFieldDescriptor kTeeFields[] = {
    { PropertyID::Point1X, UITextID::PropPoint1X,
        [](const META_DATA* o) -> double { return static_cast<const TEE*>(o)->center1.x; },
        [](META_DATA* o, double v) { static_cast<TEE*>(o)->center1.x = static_cast<float>(v); },
        PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point1Y, UITextID::PropPoint1Y,
        [](const META_DATA* o) -> double { return static_cast<const TEE*>(o)->center1.y; },
        [](META_DATA* o, double v) { static_cast<TEE*>(o)->center1.y = static_cast<float>(v); },
        PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point1Z, UITextID::PropPoint1Z,
        [](const META_DATA* o) -> double { return static_cast<const TEE*>(o)->center1.z; },
        [](META_DATA* o, double v) { static_cast<TEE*>(o)->center1.z = static_cast<float>(v); },
        PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point2X, UITextID::PropPoint2X,
        [](const META_DATA* o) -> double { return static_cast<const TEE*>(o)->center2.x; },
        [](META_DATA* o, double v) { static_cast<TEE*>(o)->center2.x = static_cast<float>(v); },
        PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point2Y, UITextID::PropPoint2Y,
        [](const META_DATA* o) -> double { return static_cast<const TEE*>(o)->center2.y; },
        [](META_DATA* o, double v) { static_cast<TEE*>(o)->center2.y = static_cast<float>(v); },
        PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point2Z, UITextID::PropPoint2Z,
        [](const META_DATA* o) -> double { return static_cast<const TEE*>(o)->center2.z; },
        [](META_DATA* o, double v) { static_cast<TEE*>(o)->center2.z = static_cast<float>(v); },
        PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::MainOutsideDiameter, UITextID::PropMainOutsideDiameter,
        [](const META_DATA* o) -> double { return static_cast<const TEE*>(o)->mainOutsideDiameter; },
        [](META_DATA* o, double v) { static_cast<TEE*>(o)->mainOutsideDiameter = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::MainInsideDiameter, UITextID::PropMainInsideDiameter,
        [](const META_DATA* o) -> double { return static_cast<const TEE*>(o)->mainInsideDiameter; },
        [](META_DATA* o, double v) { static_cast<TEE*>(o)->mainInsideDiameter = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::BranchAngle, UITextID::PropBranchAngle,
        [](const META_DATA* o) -> double { return static_cast<const TEE*>(o)->branchAngleDegrees; },
        [](META_DATA* o, double v) { static_cast<TEE*>(o)->branchAngleDegrees = static_cast<float>(v); },
        PropertyFieldKind::Float, 45.0, 135.0 },
    { PropertyID::BranchLength, UITextID::PropBranchLength,
        [](const META_DATA* o) -> double { return static_cast<const TEE*>(o)->branchLength; },
        [](META_DATA* o, double v) { static_cast<TEE*>(o)->branchLength = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::BranchOutsideDiameter, UITextID::PropBranchOutsideDiameter,
        [](const META_DATA* o) -> double { return static_cast<const TEE*>(o)->branchOutsideDiameter; },
        [](META_DATA* o, double v) { static_cast<TEE*>(o)->branchOutsideDiameter = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::BranchInsideDiameter, UITextID::PropBranchInsideDiameter,
        [](const META_DATA* o) -> double { return static_cast<const TEE*>(o)->branchInsideDiameter; },
        [](META_DATA* o, double v) { static_cast<TEE*>(o)->branchInsideDiameter = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
};

bool CrossTee(const double* values, uint8_t count, uint8_t editIndex, double newValue) {
    double f[kMaxPropertyFieldsPerType];
    CopyPipeWithEdit(f, values, count, editIndex, newValue);
    if (!(f[7] < f[6])) return false;   // Main ID < Main OD
    if (!(f[11] < f[10])) return false; // Branch ID < Branch OD
    return PipePointsDistinct(f, 0, 3);
}

// FLANGE: P1/P2, Flange OD, Bore ID, Raised Face Diameter, Raised Face Projection.
const PropertyFieldDescriptor kFlangeFields[] = {
    { PropertyID::Point1X, UITextID::PropPoint1X,
        [](const META_DATA* o) -> double { return static_cast<const FLANGE*>(o)->center1.x; },
        [](META_DATA* o, double v) { static_cast<FLANGE*>(o)->center1.x = static_cast<float>(v); },
        PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point1Y, UITextID::PropPoint1Y,
        [](const META_DATA* o) -> double { return static_cast<const FLANGE*>(o)->center1.y; },
        [](META_DATA* o, double v) { static_cast<FLANGE*>(o)->center1.y = static_cast<float>(v); },
        PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point1Z, UITextID::PropPoint1Z,
        [](const META_DATA* o) -> double { return static_cast<const FLANGE*>(o)->center1.z; },
        [](META_DATA* o, double v) { static_cast<FLANGE*>(o)->center1.z = static_cast<float>(v); },
        PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point2X, UITextID::PropPoint2X,
        [](const META_DATA* o) -> double { return static_cast<const FLANGE*>(o)->center2.x; },
        [](META_DATA* o, double v) { static_cast<FLANGE*>(o)->center2.x = static_cast<float>(v); },
        PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point2Y, UITextID::PropPoint2Y,
        [](const META_DATA* o) -> double { return static_cast<const FLANGE*>(o)->center2.y; },
        [](META_DATA* o, double v) { static_cast<FLANGE*>(o)->center2.y = static_cast<float>(v); },
        PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point2Z, UITextID::PropPoint2Z,
        [](const META_DATA* o) -> double { return static_cast<const FLANGE*>(o)->center2.z; },
        [](META_DATA* o, double v) { static_cast<FLANGE*>(o)->center2.z = static_cast<float>(v); },
        PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::FlangeOuterDiameter, UITextID::PropFlangeOuterDiameter,
        [](const META_DATA* o) -> double { return static_cast<const FLANGE*>(o)->flangeOuterDiameter; },
        [](META_DATA* o, double v) { static_cast<FLANGE*>(o)->flangeOuterDiameter = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::BoreDiameter, UITextID::PropBoreDiameter,
        [](const META_DATA* o) -> double { return static_cast<const FLANGE*>(o)->boreDiameter; },
        [](META_DATA* o, double v) { static_cast<FLANGE*>(o)->boreDiameter = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::RaisedFaceDiameter, UITextID::PropRaisedFaceDiameter,
        [](const META_DATA* o) -> double { return static_cast<const FLANGE*>(o)->raisedFaceDiameter; },
        [](META_DATA* o, double v) { static_cast<FLANGE*>(o)->raisedFaceDiameter = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::RaisedFaceProjection, UITextID::PropRaisedFaceProjection,
        [](const META_DATA* o) -> double { return static_cast<const FLANGE*>(o)->raisedFaceProjection; },
        [](META_DATA* o, double v) { static_cast<FLANGE*>(o)->raisedFaceProjection = static_cast<float>(v); },
        PropertyFieldKind::Float, 0.0, kNoMaxLimit },
};

bool CrossFlange(const double* values, uint8_t count, uint8_t editIndex, double newValue) {
    double f[kMaxPropertyFieldsPerType];
    CopyPipeWithEdit(f, values, count, editIndex, newValue);
    if (!(f[7] < f[8] && f[8] <= f[6])) return false; // Bore < RF <= Flange OD.
    return PipePointsDistinct(f, 0, 3);
}

} // namespace

extern const PropertyTypeDescriptor kElbowPropertyTable = {
    ObjectType::Elbow, kElbowFields, static_cast<uint8_t>(std::size(kElbowFields)), CrossElbow, { 0, 0 }, 1
};
extern const PropertyTypeDescriptor kTeePropertyTable = {
    ObjectType::Tee, kTeeFields, static_cast<uint8_t>(std::size(kTeeFields)), CrossTee, { 0, 3 }, 2
};
extern const PropertyTypeDescriptor kFlangePropertyTable = {
    ObjectType::Flange, kFlangeFields, static_cast<uint8_t>(std::size(kFlangeFields)), CrossFlange, { 0, 3 }, 2
};
