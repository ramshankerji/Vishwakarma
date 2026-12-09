// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

// Protobuf encode()/decode() members for the basic 3D geometry shapes declared in डेटा-सामान्य-3D.h.
// Split out of DataStorage.cpp so each shape's serialization sits beside its struct and geometry.
// Bodies are unchanged from the former EncodeXxx/DecodeXxx free functions; only the addressing
// moved from `object.field` to direct members. Shared proto helpers live in
// DataStorageProtoHelpers.h. Pipe/structure types (Elbow/Tee/Flange/LineMember) still keep their
// free codecs in DataStorage.cpp.

// Include डेटा.h first so <math.h> is pulled in (via DirectXMath) before डेटा-सामान्य-3D.h defines
// _USE_MATH_DEFINES and its own constexpr M_PI — matches the working order in DataStorage.cpp /
// विश्वकर्मा.cpp / PropertyPane.cpp.
#include "डेटा.h"
#include "डेटा-सामान्य-3D.h"

#include "DataStorageProtoHelpers.h"
#include "PropertyPane.h"

#include <algorithm>
#include <cmath>
#include <iterator>

#include "DataStorage_CONE.pb.h"
#include "DataStorage_CUBOID.pb.h"
#include "DataStorage_CYLINDER.pb.h"
#include "DataStorage_ELLIPSOID.pb.h"
#include "DataStorage_FRUSTUM_OF_CONE.pb.h"
#include "DataStorage_FRUSTUM_OF_PYRAMID.pb.h"
#include "DataStorage_PARALLELEPIPED.pb.h"
#include "DataStorage_PIPE.pb.h"
#include "DataStorage_PYRAMID.pb.h"
#include "DataStorage_SPHERE.pb.h"
#include "DataStorage_TORUS.pb.h"

// protobuf's runtime headers occupy the GLOBAL namespace `pb` (extension_set.h), so the storage
// namespace is aliased under a distinct name here. DataStorage.cpp can use plain `pb` only because
// its alias lives inside an anonymous namespace that shadows protobuf's global one.
namespace pbv = vishwakarma::storage;
using namespace VishwakarmaStorageCodec;

// ---------------------------------- encode() ----------------------------------

bool PYRAMID::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Pyramid message;
    for (const XMFLOAT3& vertex : vertices) {
        WritePoint3(message.add_vertices(), vertex);
    }
    for (const XMHALF4& color : colors) {
        WriteColor4(message.add_colors(), color);
    }
    if (!placement.IsIdentity()) WritePlacement(message.mutable_placement(), placement);
    return SerializeMessage(message, payload, errorMessage);
}

bool CUBOID::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Cuboid message;
    WritePoint3(message.mutable_center(), center);
    WritePoint3(message.mutable_size(), size);
    message.set_qx(orientation.x);
    message.set_qy(orientation.y);
    message.set_qz(orientation.z);
    message.set_qw(orientation.w);
    WriteColor4(message.mutable_color(), colors);
    if (!placement.IsIdentity()) WritePlacement(message.mutable_placement(), placement);
    return SerializeMessage(message, payload, errorMessage);
}

bool CONE::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Cone message;
    WritePoint3(message.mutable_apex(), apex);
    WritePoint3(message.mutable_base_center(), baseCenter);
    message.set_radius(radius);
    WriteColor4(message.mutable_color_base(), colorBase);
    WriteColor4(message.mutable_color_incline(), colorIncline);
    if (!placement.IsIdentity()) WritePlacement(message.mutable_placement(), placement);
    return SerializeMessage(message, payload, errorMessage);
}

bool CYLINDER::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Cylinder message;
    WritePoint3(message.mutable_p1(), p1);
    WritePoint3(message.mutable_p2(), p2);
    message.set_radius(radius);
    WriteColor4(message.mutable_color_base(), colorBase);
    WriteColor4(message.mutable_color_top(), colorTop);
    WriteColor4(message.mutable_color_incline(), colorIncline);
    if (!placement.IsIdentity()) WritePlacement(message.mutable_placement(), placement);
    return SerializeMessage(message, payload, errorMessage);
}

bool PARALLELEPIPED::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Parallelepiped message;
    for (const XMFLOAT3& vertex : vertices) {
        WritePoint3(message.add_vertices(), vertex);
    }
    WriteColor4(message.mutable_color(), colors);
    if (!placement.IsIdentity()) WritePlacement(message.mutable_placement(), placement);
    return SerializeMessage(message, payload, errorMessage);
}

bool SPHERE::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Sphere message;
    WritePoint3(message.mutable_center(), center);
    message.set_radius(radius);
    WriteColor4(message.mutable_color(), color);
    if (!placement.IsIdentity()) WritePlacement(message.mutable_placement(), placement);
    return SerializeMessage(message, payload, errorMessage);
}

bool TORUS::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Torus message;
    WritePoint3(message.mutable_center(), center);
    message.set_major_radius(majorRadius);
    message.set_minor_radius(minorRadius);
    WriteColor4(message.mutable_color(), color);
    if (!placement.IsIdentity()) WritePlacement(message.mutable_placement(), placement);
    return SerializeMessage(message, payload, errorMessage);
}

bool ELLIPSOID::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Ellipsoid message;
    WritePoint3(message.mutable_center(), center);
    message.set_radius_x(radiusX);
    message.set_radius_y(radiusY);
    message.set_radius_z(radiusZ);
    WriteColor4(message.mutable_color(), color);
    if (!placement.IsIdentity()) WritePlacement(message.mutable_placement(), placement);
    return SerializeMessage(message, payload, errorMessage);
}

bool FRUSTUM_OF_PYRAMID::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::FrustumOfPyramid message;
    for (const XMFLOAT3& vertex : vertices) {
        WritePoint3(message.add_vertices(), vertex);
    }
    WriteColor4(message.mutable_color_base(), colorBase);
    WriteColor4(message.mutable_color_top(), colorTop);
    WriteColor4(message.mutable_color_incline(), colorIncline);
    if (!placement.IsIdentity()) WritePlacement(message.mutable_placement(), placement);
    return SerializeMessage(message, payload, errorMessage);
}

bool FRUSTUM_OF_CONE::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::FrustumOfCone message;
    WritePoint3(message.mutable_bottom_center(), bottomCenter);
    WritePoint3(message.mutable_top_center(), topCenter);
    message.set_bottom_radius(bottomRadius);
    message.set_top_radius(topRadius);
    WriteColor4(message.mutable_color_base(), colorBase);
    WriteColor4(message.mutable_color_top(), colorTop);
    WriteColor4(message.mutable_color_incline(), colorIncline);
    if (!placement.IsIdentity()) WritePlacement(message.mutable_placement(), placement);
    return SerializeMessage(message, payload, errorMessage);
}

bool PIPE::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Pipe message;
    WritePoint3(message.mutable_center1(), center1);
    WritePoint3(message.mutable_center2(), center2);
    message.set_outside_diameter(outsideDiameter);
    message.set_inside_diameter(insideDiameter);
    WriteColor4(message.mutable_color_outer(), colorOuter);
    WriteColor4(message.mutable_color_inner(), colorInner);
    WriteColor4(message.mutable_color_cap(), colorCap);
    if (!placement.IsIdentity()) WritePlacement(message.mutable_placement(), placement);
    return SerializeMessage(message, payload, errorMessage);
}

// ---------------------------------- decode() ----------------------------------

bool PYRAMID::decode(const std::vector<uint8_t>& payload) {
    pbv::Pyramid message;
    if (!ParseMessage(payload, message)) return false;

    vertices.clear();
    vertices.reserve(message.vertices_size());
    for (int i = 0; i < message.vertices_size(); ++i) {
        vertices.push_back(ReadPoint3(message.vertices(i)));
    }

    colors.clear();
    colors.reserve(message.colors_size());
    for (int i = 0; i < message.colors_size(); ++i) {
        colors.push_back(ReadColor4(message.colors(i)));
    }
    if (colors.empty()) colors.push_back(DefaultColor4());

    placement = message.has_placement() ? ReadPlacement(message.placement()) : Placement3D{};
    return vertices.size() >= 4;
}

bool CUBOID::decode(const std::vector<uint8_t>& payload) {
    pbv::Cuboid message;
    if (!ParseMessage(payload, message)) return false;

    center = message.has_center() ? ReadPoint3(message.center()) : XMFLOAT3{};
    size = message.has_size() ? ReadPoint3(message.size()) : XMFLOAT3{ 1.0f, 1.0f, 1.0f };
    orientation =
        ReadQuaternionOrIdentity(message.qx(), message.qy(), message.qz(), message.qw());
    colors = message.has_color() ? ReadColor4(message.color()) : DefaultColor4();
    placement = message.has_placement() ? ReadPlacement(message.placement()) : Placement3D{};
    /* A file written before the storage reshape carries only the reserved corner-vertex field, so
    every field read above defaults and this box arrives 1x1x1 at the origin. That is a STALE FILE,
    not a decode failure - the software is unreleased and there is no migration. Delete and remake. */
    return true;
}

bool CONE::decode(const std::vector<uint8_t>& payload) {
    pbv::Cone message;
    if (!ParseMessage(payload, message)) return false;

    apex = message.has_apex() ? ReadPoint3(message.apex()) : XMFLOAT3{};
    baseCenter = message.has_base_center() ? ReadPoint3(message.base_center()) : XMFLOAT3{};
    radius = message.radius();
    colorBase = message.has_color_base() ? ReadColor4(message.color_base()) : DefaultColor4();
    colorIncline = message.has_color_incline() ? ReadColor4(message.color_incline()) : DefaultColor4();
    placement = message.has_placement() ? ReadPlacement(message.placement()) : Placement3D{};
    return true;
}

bool CYLINDER::decode(const std::vector<uint8_t>& payload) {
    pbv::Cylinder message;
    if (!ParseMessage(payload, message)) return false;

    p1 = message.has_p1() ? ReadPoint3(message.p1()) : XMFLOAT3{};
    p2 = message.has_p2() ? ReadPoint3(message.p2()) : XMFLOAT3{};
    radius = message.radius();
    colorBase = message.has_color_base() ? ReadColor4(message.color_base()) : DefaultColor4();
    colorTop = message.has_color_top() ? ReadColor4(message.color_top()) : DefaultColor4();
    colorIncline = message.has_color_incline() ? ReadColor4(message.color_incline()) : DefaultColor4();
    placement = message.has_placement() ? ReadPlacement(message.placement()) : Placement3D{};
    return true;
}

bool PARALLELEPIPED::decode(const std::vector<uint8_t>& payload) {
    pbv::Parallelepiped message;
    if (!ParseMessage(payload, message)) return false;

    vertices.clear();
    vertices.reserve(message.vertices_size());
    for (int i = 0; i < message.vertices_size(); ++i) {
        vertices.push_back(ReadPoint3(message.vertices(i)));
    }
    colors = message.has_color() ? ReadColor4(message.color()) : DefaultColor4();
    placement = message.has_placement() ? ReadPlacement(message.placement()) : Placement3D{};
    return vertices.size() >= 8;
}

bool SPHERE::decode(const std::vector<uint8_t>& payload) {
    pbv::Sphere message;
    if (!ParseMessage(payload, message)) return false;

    center = message.has_center() ? ReadPoint3(message.center()) : XMFLOAT3{};
    radius = message.radius();
    color = message.has_color() ? ReadColor4(message.color()) : DefaultColor4();
    placement = message.has_placement() ? ReadPlacement(message.placement()) : Placement3D{};
    return true;
}

bool TORUS::decode(const std::vector<uint8_t>& payload) {
    pbv::Torus message;
    if (!ParseMessage(payload, message)) return false;

    center = message.has_center() ? ReadPoint3(message.center()) : XMFLOAT3{};
    majorRadius = message.major_radius() > 0.0f ? message.major_radius() : 0.5f;
    minorRadius = message.minor_radius() > 0.0f ? message.minor_radius() : 0.125f;
    color = message.has_color() ? ReadColor4(message.color()) : DefaultColor4();
    placement = message.has_placement() ? ReadPlacement(message.placement()) : Placement3D{};
    return true;
}

bool ELLIPSOID::decode(const std::vector<uint8_t>& payload) {
    pbv::Ellipsoid message;
    if (!ParseMessage(payload, message)) return false;

    center = message.has_center() ? ReadPoint3(message.center()) : XMFLOAT3{};
    radiusX = message.radius_x() > 0.0f ? message.radius_x() : 0.5f;
    radiusY = message.radius_y() > 0.0f ? message.radius_y() : 0.5f;
    radiusZ = message.radius_z() > 0.0f ? message.radius_z() : 0.5f;
    color = message.has_color() ? ReadColor4(message.color()) : DefaultColor4();
    placement = message.has_placement() ? ReadPlacement(message.placement()) : Placement3D{};
    return true;
}

bool FRUSTUM_OF_PYRAMID::decode(const std::vector<uint8_t>& payload) {
    pbv::FrustumOfPyramid message;
    if (!ParseMessage(payload, message)) return false;

    vertices.clear();
    vertices.reserve(message.vertices_size());
    for (int i = 0; i < message.vertices_size(); ++i) {
        vertices.push_back(ReadPoint3(message.vertices(i)));
    }
    colorBase = message.has_color_base() ? ReadColor4(message.color_base()) : DefaultColor4();
    colorTop = message.has_color_top() ? ReadColor4(message.color_top()) : DefaultColor4();
    colorIncline = message.has_color_incline() ? ReadColor4(message.color_incline()) : DefaultColor4();
    placement = message.has_placement() ? ReadPlacement(message.placement()) : Placement3D{};
    return vertices.size() >= 8;
}

bool FRUSTUM_OF_CONE::decode(const std::vector<uint8_t>& payload) {
    pbv::FrustumOfCone message;
    if (!ParseMessage(payload, message)) return false;

    bottomCenter = message.has_bottom_center() ? ReadPoint3(message.bottom_center()) : XMFLOAT3{};
    topCenter = message.has_top_center() ? ReadPoint3(message.top_center()) : XMFLOAT3{};
    bottomRadius = message.bottom_radius();
    topRadius = message.top_radius();
    colorBase = message.has_color_base() ? ReadColor4(message.color_base()) : DefaultColor4();
    colorTop = message.has_color_top() ? ReadColor4(message.color_top()) : DefaultColor4();
    colorIncline = message.has_color_incline() ? ReadColor4(message.color_incline()) : DefaultColor4();
    placement = message.has_placement() ? ReadPlacement(message.placement()) : Placement3D{};
    return true;
}

bool PIPE::decode(const std::vector<uint8_t>& payload) {
    pbv::Pipe message;
    if (!ParseMessage(payload, message)) return false;

    center1 = message.has_center1() ? ReadPoint3(message.center1()) : XMFLOAT3{};
    center2 = message.has_center2() ? ReadPoint3(message.center2()) : XMFLOAT3{};
    outsideDiameter = message.outside_diameter();
    insideDiameter = message.inside_diameter();
    colorOuter = message.has_color_outer() ? ReadColor4(message.color_outer()) : DefaultColor4();
    colorInner = message.has_color_inner() ? ReadColor4(message.color_inner()) : DefaultColor4();
    colorCap = message.has_color_cap() ? ReadColor4(message.color_cap()) : DefaultColor4();
    placement = message.has_placement() ? ReadPlacement(message.placement()) : Placement3D{};
    return true;
}

// --------------------------- Properties Pane Tables ---------------------------
// Per Placement C (propertiesPane.md), each domain's compile-time descriptor tables and
// cross-field validators sit beside its struct codec in its own .cpp, keeping डेटा-सामान्य-3D.h
// free of UI/Properties dependencies and PropertyPane.cpp a thin central registry.

namespace {

using VishwakarmaStorage::ObjectType;

// SPHERE: Center X/Y/Z, Radius.
const PropertyFieldDescriptor kSphereFields[] = {
    { PropertyID::CenterX, UITextID::PropCenterX, [](const META_DATA* o) -> double { return static_cast<const SPHERE*>(o)->center.x; },
        [](META_DATA* o, double v) { static_cast<SPHERE*>(o)->center.x = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterY, UITextID::PropCenterY, [](const META_DATA* o) -> double { return static_cast<const SPHERE*>(o)->center.y; },
        [](META_DATA* o, double v) { static_cast<SPHERE*>(o)->center.y = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterZ, UITextID::PropCenterZ, [](const META_DATA* o) -> double { return static_cast<const SPHERE*>(o)->center.z; },
        [](META_DATA* o, double v) { static_cast<SPHERE*>(o)->center.z = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Radius, UITextID::PropRadius, [](const META_DATA* o) -> double { return static_cast<const SPHERE*>(o)->radius; },
        [](META_DATA* o, double v) { static_cast<SPHERE*>(o)->radius = static_cast<float>(v); }, PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
};

// CYLINDER: P1 X/Y/Z, P2 X/Y/Z, Radius.
const PropertyFieldDescriptor kCylinderFields[] = {
    { PropertyID::Point1X, UITextID::PropPoint1X, [](const META_DATA* o) -> double { return static_cast<const CYLINDER*>(o)->p1.x; },
        [](META_DATA* o, double v) { static_cast<CYLINDER*>(o)->p1.x = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point1Y, UITextID::PropPoint1Y, [](const META_DATA* o) -> double { return static_cast<const CYLINDER*>(o)->p1.y; },
        [](META_DATA* o, double v) { static_cast<CYLINDER*>(o)->p1.y = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point1Z, UITextID::PropPoint1Z, [](const META_DATA* o) -> double { return static_cast<const CYLINDER*>(o)->p1.z; },
        [](META_DATA* o, double v) { static_cast<CYLINDER*>(o)->p1.z = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point2X, UITextID::PropPoint2X, [](const META_DATA* o) -> double { return static_cast<const CYLINDER*>(o)->p2.x; },
        [](META_DATA* o, double v) { static_cast<CYLINDER*>(o)->p2.x = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point2Y, UITextID::PropPoint2Y, [](const META_DATA* o) -> double { return static_cast<const CYLINDER*>(o)->p2.y; },
        [](META_DATA* o, double v) { static_cast<CYLINDER*>(o)->p2.y = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point2Z, UITextID::PropPoint2Z, [](const META_DATA* o) -> double { return static_cast<const CYLINDER*>(o)->p2.z; },
        [](META_DATA* o, double v) { static_cast<CYLINDER*>(o)->p2.z = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Radius, UITextID::PropRadius, [](const META_DATA* o) -> double { return static_cast<const CYLINDER*>(o)->radius; },
        [](META_DATA* o, double v) { static_cast<CYLINDER*>(o)->radius = static_cast<float>(v); }, PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
};

/* CUBOID's authored orientation is stored as a unit QUATERNION, which is not something a user types
into a properties field, so the pane shows XYZ Euler angles in DEGREES and solves back on write. */
void CuboidEulerDegrees(const CUBOID* box, float* out) {
    DirectX::XMFLOAT4X4 m;
    DirectX::XMStoreFloat4x4(&m,
        DirectX::XMMatrixRotationQuaternion(DirectX::XMLoadFloat4(&box->orientation)));
    const float kToDegrees = 180.0f / M_PI;
    const float m02 = std::clamp(m._13, -1.0f, 1.0f);
    if (std::abs(m02) > 0.9999f) {
        out[0] = std::atan2(-m._32, m._22) * kToDegrees;
        out[1] = std::asin(m02) * kToDegrees;
        out[2] = 0.0f;
        return;
    }
    out[0] = std::atan2(-m._23, m._33) * kToDegrees;
    out[1] = std::asin(m02) * kToDegrees;
    out[2] = std::atan2(-m._12, m._11) * kToDegrees;
}

float CuboidEulerComponent(const META_DATA* o, int axis) {
    float euler[3];
    CuboidEulerDegrees(static_cast<const CUBOID*>(o), euler);
    return euler[axis];
}

void SetCuboidEulerComponent(META_DATA* o, int axis, float degrees) {
    CUBOID* box = static_cast<CUBOID*>(o);
    float euler[3];
    CuboidEulerDegrees(box, euler);
    euler[axis] = degrees;
    const float kToRadians = M_PI / 180.0f;
    DirectX::XMStoreFloat4(&box->orientation, DirectX::XMQuaternionRotationRollPitchYaw(
        euler[0] * kToRadians, euler[1] * kToRadians, euler[2] * kToRadians));
}

// CUBOID: Center X/Y/Z, Size X/Y/Z (full edge lengths), Rotation X/Y/Z (degrees).
const PropertyFieldDescriptor kCuboidFields[] = {
    { PropertyID::CenterX, UITextID::PropCenterX, [](const META_DATA* o) -> double { return static_cast<const CUBOID*>(o)->center.x; },
        [](META_DATA* o, double v) { static_cast<CUBOID*>(o)->center.x = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterY, UITextID::PropCenterY, [](const META_DATA* o) -> double { return static_cast<const CUBOID*>(o)->center.y; },
        [](META_DATA* o, double v) { static_cast<CUBOID*>(o)->center.y = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterZ, UITextID::PropCenterZ, [](const META_DATA* o) -> double { return static_cast<const CUBOID*>(o)->center.z; },
        [](META_DATA* o, double v) { static_cast<CUBOID*>(o)->center.z = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::SizeX, UITextID::PropSizeX, [](const META_DATA* o) -> double { return static_cast<const CUBOID*>(o)->size.x; },
        [](META_DATA* o, double v) { static_cast<CUBOID*>(o)->size.x = static_cast<float>(v); }, PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::SizeY, UITextID::PropSizeY, [](const META_DATA* o) -> double { return static_cast<const CUBOID*>(o)->size.y; },
        [](META_DATA* o, double v) { static_cast<CUBOID*>(o)->size.y = static_cast<float>(v); }, PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::SizeZ, UITextID::PropSizeZ, [](const META_DATA* o) -> double { return static_cast<const CUBOID*>(o)->size.z; },
        [](META_DATA* o, double v) { static_cast<CUBOID*>(o)->size.z = static_cast<float>(v); }, PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::RotationX, UITextID::PropRotationX, [](const META_DATA* o) -> double { return CuboidEulerComponent(o, 0); },
        [](META_DATA* o, double v) { SetCuboidEulerComponent(o, 0, static_cast<float>(v)); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::RotationY, UITextID::PropRotationY, [](const META_DATA* o) -> double { return CuboidEulerComponent(o, 1); },
        [](META_DATA* o, double v) { SetCuboidEulerComponent(o, 1, static_cast<float>(v)); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::RotationZ, UITextID::PropRotationZ, [](const META_DATA* o) -> double { return CuboidEulerComponent(o, 2); },
        [](META_DATA* o, double v) { SetCuboidEulerComponent(o, 2, static_cast<float>(v)); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
};

// CONE: Apex X/Y/Z, Base Center X/Y/Z, Radius.
const PropertyFieldDescriptor kConeFields[] = {
    { PropertyID::ApexX, UITextID::PropApexX, [](const META_DATA* o) -> double { return static_cast<const CONE*>(o)->apex.x; },
        [](META_DATA* o, double v) { static_cast<CONE*>(o)->apex.x = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::ApexY, UITextID::PropApexY, [](const META_DATA* o) -> double { return static_cast<const CONE*>(o)->apex.y; },
        [](META_DATA* o, double v) { static_cast<CONE*>(o)->apex.y = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::ApexZ, UITextID::PropApexZ, [](const META_DATA* o) -> double { return static_cast<const CONE*>(o)->apex.z; },
        [](META_DATA* o, double v) { static_cast<CONE*>(o)->apex.z = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::BaseCenterX, UITextID::PropBaseCenterX, [](const META_DATA* o) -> double { return static_cast<const CONE*>(o)->baseCenter.x; },
        [](META_DATA* o, double v) { static_cast<CONE*>(o)->baseCenter.x = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::BaseCenterY, UITextID::PropBaseCenterY, [](const META_DATA* o) -> double { return static_cast<const CONE*>(o)->baseCenter.y; },
        [](META_DATA* o, double v) { static_cast<CONE*>(o)->baseCenter.y = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::BaseCenterZ, UITextID::PropBaseCenterZ, [](const META_DATA* o) -> double { return static_cast<const CONE*>(o)->baseCenter.z; },
        [](META_DATA* o, double v) { static_cast<CONE*>(o)->baseCenter.z = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Radius, UITextID::PropRadius, [](const META_DATA* o) -> double { return static_cast<const CONE*>(o)->radius; },
        [](META_DATA* o, double v) { static_cast<CONE*>(o)->radius = static_cast<float>(v); }, PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
};

// TORUS: Center X/Y/Z, Major Radius, Minor Radius.
const PropertyFieldDescriptor kTorusFields[] = {
    { PropertyID::CenterX, UITextID::PropCenterX, [](const META_DATA* o) -> double { return static_cast<const TORUS*>(o)->center.x; },
        [](META_DATA* o, double v) { static_cast<TORUS*>(o)->center.x = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterY, UITextID::PropCenterY, [](const META_DATA* o) -> double { return static_cast<const TORUS*>(o)->center.y; },
        [](META_DATA* o, double v) { static_cast<TORUS*>(o)->center.y = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterZ, UITextID::PropCenterZ, [](const META_DATA* o) -> double { return static_cast<const TORUS*>(o)->center.z; },
        [](META_DATA* o, double v) { static_cast<TORUS*>(o)->center.z = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::MajorRadius, UITextID::PropMajorRadius, [](const META_DATA* o) -> double { return static_cast<const TORUS*>(o)->majorRadius; },
        [](META_DATA* o, double v) { static_cast<TORUS*>(o)->majorRadius = static_cast<float>(v); }, PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::MinorRadius, UITextID::PropMinorRadius, [](const META_DATA* o) -> double { return static_cast<const TORUS*>(o)->minorRadius; },
        [](META_DATA* o, double v) { static_cast<TORUS*>(o)->minorRadius = static_cast<float>(v); }, PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
};

// ELLIPSOID: Center X/Y/Z, Radius X/Y/Z.
const PropertyFieldDescriptor kEllipsoidFields[] = {
    { PropertyID::CenterX, UITextID::PropCenterX, [](const META_DATA* o) -> double { return static_cast<const ELLIPSOID*>(o)->center.x; },
        [](META_DATA* o, double v) { static_cast<ELLIPSOID*>(o)->center.x = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterY, UITextID::PropCenterY, [](const META_DATA* o) -> double { return static_cast<const ELLIPSOID*>(o)->center.y; },
        [](META_DATA* o, double v) { static_cast<ELLIPSOID*>(o)->center.y = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterZ, UITextID::PropCenterZ, [](const META_DATA* o) -> double { return static_cast<const ELLIPSOID*>(o)->center.z; },
        [](META_DATA* o, double v) { static_cast<ELLIPSOID*>(o)->center.z = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::RadiusX, UITextID::PropRadiusX, [](const META_DATA* o) -> double { return static_cast<const ELLIPSOID*>(o)->radiusX; },
        [](META_DATA* o, double v) { static_cast<ELLIPSOID*>(o)->radiusX = static_cast<float>(v); }, PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::RadiusY, UITextID::PropRadiusY, [](const META_DATA* o) -> double { return static_cast<const ELLIPSOID*>(o)->radiusY; },
        [](META_DATA* o, double v) { static_cast<ELLIPSOID*>(o)->radiusY = static_cast<float>(v); }, PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::RadiusZ, UITextID::PropRadiusZ, [](const META_DATA* o) -> double { return static_cast<const ELLIPSOID*>(o)->radiusZ; },
        [](META_DATA* o, double v) { static_cast<ELLIPSOID*>(o)->radiusZ = static_cast<float>(v); }, PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
};

// PIPE: Center1 X/Y/Z, Center2 X/Y/Z, Outside Diameter, Inside Diameter.
const PropertyFieldDescriptor kPipeFields[] = {
    { PropertyID::Point1X, UITextID::PropPoint1X, [](const META_DATA* o) -> double { return static_cast<const PIPE*>(o)->center1.x; },
        [](META_DATA* o, double v) { static_cast<PIPE*>(o)->center1.x = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point1Y, UITextID::PropPoint1Y, [](const META_DATA* o) -> double { return static_cast<const PIPE*>(o)->center1.y; },
        [](META_DATA* o, double v) { static_cast<PIPE*>(o)->center1.y = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point1Z, UITextID::PropPoint1Z, [](const META_DATA* o) -> double { return static_cast<const PIPE*>(o)->center1.z; },
        [](META_DATA* o, double v) { static_cast<PIPE*>(o)->center1.z = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point2X, UITextID::PropPoint2X, [](const META_DATA* o) -> double { return static_cast<const PIPE*>(o)->center2.x; },
        [](META_DATA* o, double v) { static_cast<PIPE*>(o)->center2.x = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point2Y, UITextID::PropPoint2Y, [](const META_DATA* o) -> double { return static_cast<const PIPE*>(o)->center2.y; },
        [](META_DATA* o, double v) { static_cast<PIPE*>(o)->center2.y = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point2Z, UITextID::PropPoint2Z, [](const META_DATA* o) -> double { return static_cast<const PIPE*>(o)->center2.z; },
        [](META_DATA* o, double v) { static_cast<PIPE*>(o)->center2.z = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::OutsideDiameter, UITextID::PropOutsideDiameter, [](const META_DATA* o) -> double { return static_cast<const PIPE*>(o)->outsideDiameter; },
        [](META_DATA* o, double v) { static_cast<PIPE*>(o)->outsideDiameter = static_cast<float>(v); }, PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::InsideDiameter, UITextID::PropInsideDiameter, [](const META_DATA* o) -> double { return static_cast<const PIPE*>(o)->insideDiameter; },
        [](META_DATA* o, double v) { static_cast<PIPE*>(o)->insideDiameter = static_cast<float>(v); }, PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
};

// FRUSTUM_OF_CONE: Bottom Center X/Y/Z, Top Center X/Y/Z, Bottom Radius, Top Radius.
const PropertyFieldDescriptor kFrustumOfConeFields[] = {
    { PropertyID::BottomCenterX, UITextID::PropBottomCenterX, [](const META_DATA* o) -> double { return static_cast<const FRUSTUM_OF_CONE*>(o)->bottomCenter.x; },
        [](META_DATA* o, double v) { static_cast<FRUSTUM_OF_CONE*>(o)->bottomCenter.x = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::BottomCenterY, UITextID::PropBottomCenterY, [](const META_DATA* o) -> double { return static_cast<const FRUSTUM_OF_CONE*>(o)->bottomCenter.y; },
        [](META_DATA* o, double v) { static_cast<FRUSTUM_OF_CONE*>(o)->bottomCenter.y = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::BottomCenterZ, UITextID::PropBottomCenterZ, [](const META_DATA* o) -> double { return static_cast<const FRUSTUM_OF_CONE*>(o)->bottomCenter.z; },
        [](META_DATA* o, double v) { static_cast<FRUSTUM_OF_CONE*>(o)->bottomCenter.z = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::TopCenterX, UITextID::PropTopCenterX, [](const META_DATA* o) -> double { return static_cast<const FRUSTUM_OF_CONE*>(o)->topCenter.x; },
        [](META_DATA* o, double v) { static_cast<FRUSTUM_OF_CONE*>(o)->topCenter.x = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::TopCenterY, UITextID::PropTopCenterY, [](const META_DATA* o) -> double { return static_cast<const FRUSTUM_OF_CONE*>(o)->topCenter.y; },
        [](META_DATA* o, double v) { static_cast<FRUSTUM_OF_CONE*>(o)->topCenter.y = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::TopCenterZ, UITextID::PropTopCenterZ, [](const META_DATA* o) -> double { return static_cast<const FRUSTUM_OF_CONE*>(o)->topCenter.z; },
        [](META_DATA* o, double v) { static_cast<FRUSTUM_OF_CONE*>(o)->topCenter.z = static_cast<float>(v); }, PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::BottomRadius, UITextID::PropBottomRadius, [](const META_DATA* o) -> double { return static_cast<const FRUSTUM_OF_CONE*>(o)->bottomRadius; },
        [](META_DATA* o, double v) { static_cast<FRUSTUM_OF_CONE*>(o)->bottomRadius = static_cast<float>(v); }, PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::TopRadius, UITextID::PropTopRadius, [](const META_DATA* o) -> double { return static_cast<const FRUSTUM_OF_CONE*>(o)->topRadius; },
        [](META_DATA* o, double v) { static_cast<FRUSTUM_OF_CONE*>(o)->topRadius = static_cast<float>(v); }, PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
};

void CopyWithEdit(double* dst, const double* src, uint8_t count, uint8_t editIndex, double newValue) {
    for (uint8_t i = 0; i < count && i < kMaxPropertyFieldsPerType; ++i) dst[i] = src[i];
    if (editIndex < count && editIndex < kMaxPropertyFieldsPerType) dst[editIndex] = newValue;
}

bool PointsDistinct(const double* v, int a, int b) {
    return !(v[a] == v[b] && v[a + 1] == v[b + 1] && v[a + 2] == v[b + 2]);
}

bool CrossTwoPoints(const double* values, uint8_t count, uint8_t editIndex, double newValue) {
    double f[kMaxPropertyFieldsPerType]; CopyWithEdit(f, values, count, editIndex, newValue);
    return PointsDistinct(f, 0, 3);
}

bool CrossTorus(const double* values, uint8_t count, uint8_t editIndex, double newValue) {
    double f[kMaxPropertyFieldsPerType]; CopyWithEdit(f, values, count, editIndex, newValue);
    return f[4] < f[3];
}

bool CrossPipe(const double* values, uint8_t count, uint8_t editIndex, double newValue) {
    double f[kMaxPropertyFieldsPerType]; CopyWithEdit(f, values, count, editIndex, newValue);
    if (!(f[7] < f[6])) return false;
    return PointsDistinct(f, 0, 3);
}

} // namespace

extern const PropertyTypeDescriptor kSpherePropertyTable = {
    ObjectType::Sphere, kSphereFields, static_cast<uint8_t>(std::size(kSphereFields)), nullptr, { 0, 0 }, 1
};
extern const PropertyTypeDescriptor kCylinderPropertyTable = {
    ObjectType::Cylinder, kCylinderFields, static_cast<uint8_t>(std::size(kCylinderFields)), CrossTwoPoints, { 0, 3 }, 2
};
extern const PropertyTypeDescriptor kConePropertyTable = {
    ObjectType::Cone, kConeFields, static_cast<uint8_t>(std::size(kConeFields)), nullptr, { 0, 3 }, 2
};
extern const PropertyTypeDescriptor kTorusPropertyTable = {
    ObjectType::Torus, kTorusFields, static_cast<uint8_t>(std::size(kTorusFields)), CrossTorus, { 0, 0 }, 1
};
extern const PropertyTypeDescriptor kEllipsoidPropertyTable = {
    ObjectType::Ellipsoid, kEllipsoidFields, static_cast<uint8_t>(std::size(kEllipsoidFields)), nullptr, { 0, 0 }, 1
};
extern const PropertyTypeDescriptor kPipePropertyTable = {
    ObjectType::Pipe, kPipeFields, static_cast<uint8_t>(std::size(kPipeFields)), CrossPipe, { 0, 3 }, 2
};
extern const PropertyTypeDescriptor kFrustumOfConePropertyTable = {
    ObjectType::FrustumOfCone, kFrustumOfConeFields, static_cast<uint8_t>(std::size(kFrustumOfConeFields)), CrossTwoPoints, { 0, 3 }, 2
};
extern const PropertyTypeDescriptor kCuboidPropertyTable = {
    ObjectType::Cuboid, kCuboidFields, static_cast<uint8_t>(std::size(kCuboidFields)), nullptr, { 0, 0 }, 1
};
