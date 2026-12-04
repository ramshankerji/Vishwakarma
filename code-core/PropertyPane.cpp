// Copyright (c) 2026-Present : Ram Shanker: All rights reserved.

// Thin central registry, validation, and display/apply helpers for the right-side Properties Pane.
// Design document: website/content/software/propertiesPane.md
//
// Per Placement C, individual type descriptor tables live in their owning domain .cpp files
// (डेटा-सामान्य-3D.cpp, डेटा-संरचना.cpp, डेटा-सामान्य-2D.cpp, ...), keeping this file small and
// avoiding cross-discipline merge conflicts as the type catalog grows.

#include "PropertyPane.h"

// डेटा-सामान्य-3D.h defines _USE_MATH_DEFINES then declares its own `constexpr float M_PI`, which only
// compiles when <math.h> was already pulled in (via DirectXMath in डेटा.h) *before* that define.
#include "डेटा.h"
#include "डेटा-सामान्य-3D.h" // PlacementForObject

#include <cmath>    // std::isfinite
#include <iterator> // std::size

using VishwakarmaStorage::ObjectType;

// Domain-owned property descriptor tables (defined in their respective डेटा-*.cpp files).
extern const PropertyTypeDescriptor kSpherePropertyTable;
extern const PropertyTypeDescriptor kCylinderPropertyTable;
extern const PropertyTypeDescriptor kConePropertyTable;
extern const PropertyTypeDescriptor kTorusPropertyTable;
extern const PropertyTypeDescriptor kEllipsoidPropertyTable;
extern const PropertyTypeDescriptor kPipePropertyTable;
extern const PropertyTypeDescriptor kFrustumOfConePropertyTable;
extern const PropertyTypeDescriptor kCuboidPropertyTable;
extern const PropertyTypeDescriptor kLineMemberPropertyTable;
extern const PropertyTypeDescriptor kLine2DPropertyTable;
extern const PropertyTypeDescriptor kCircle2DPropertyTable;
extern const PropertyTypeDescriptor kEllipse2DPropertyTable;
extern const PropertyTypeDescriptor kArc2DPropertyTable;

namespace {

const PropertyTypeDescriptor* const kPropertyTableRegistry[] = {
    &kSpherePropertyTable,
    &kCylinderPropertyTable,
    &kConePropertyTable,
    &kTorusPropertyTable,
    &kEllipsoidPropertyTable,
    &kPipePropertyTable,
    &kFrustumOfConePropertyTable,
    &kLineMemberPropertyTable,
    &kCuboidPropertyTable,
    &kLine2DPropertyTable,
    &kCircle2DPropertyTable,
    &kEllipse2DPropertyTable,
    &kArc2DPropertyTable,
};

// Which point triple a field belongs to, or kNoPointGroup when it is a scalar.
uint8_t PointGroupOfField(const PropertyTypeDescriptor& table, uint8_t fieldIndex) {
    for (uint8_t g = 0; g < table.pointGroupCount && g < kMaxPointGroups; ++g) {
        const uint8_t first = table.pointGroupFirstField[g];
        if (fieldIndex >= first && fieldIndex < static_cast<uint8_t>(first + 3)) return g;
    }
    return kNoPointGroup;
}

} // namespace

const PropertyTypeDescriptor* FindPropertyTable(ObjectType objectType) {
    for (size_t i = 0; i < std::size(kPropertyTableRegistry); ++i) {
        if (kPropertyTableRegistry[i]->objectType == objectType) return kPropertyTableRegistry[i];
    }
    return nullptr;
}

bool ValidatePropertyEdit(const PropertyTypeDescriptor& table, const double* values, uint8_t count,
    uint8_t editIndex, double newValue) {
    if (editIndex >= table.fieldCount) return false;
    if (!std::isfinite(newValue)) return false;
    if (table.fields[editIndex].mustBePositive && newValue <= 0.0) return false;
    if (table.validateCrossField && !table.validateCrossField(values, count, editIndex, newValue)) {
        return false;
    }
    return true;
}

void ReadPropertyValuesRaw(const PropertyTypeDescriptor& table, const META_DATA* object, double* out) {
    if (!object || !out) return;
    for (uint8_t i = 0; i < table.fieldCount; ++i) out[i] = table.fields[i].get(object);
}

void ReadPropertyValuesForDisplay(const PropertyTypeDescriptor& table, const META_DATA* object,
    double* out) {
    if (!object || !out) return;
    ReadPropertyValuesRaw(table, object, out);

    // const_cast: PlacementForObject is the one switch over the 15 types and hands back a mutable
    // pointer because the move producer writes through it; this path only reads.
    const Placement3D* placement =
        PlacementForObject(table.objectType, const_cast<META_DATA*>(object));
    if (!placement || placement->IsIdentity()) return; // Authored == world; nothing to convert.

    for (uint8_t g = 0; g < table.pointGroupCount && g < kMaxPointGroups; ++g) {
        const uint8_t b = table.pointGroupFirstField[g];
        if (static_cast<uint8_t>(b + 3) > table.fieldCount) continue;
        DirectX::XMFLOAT3 world;
        DirectX::XMStoreFloat3(&world, placement->TransformPoint(DirectX::XMVectorSet(
            static_cast<float>(out[b]), static_cast<float>(out[b + 1]),
            static_cast<float>(out[b + 2]), 1.0f)));
        out[b] = world.x; out[b + 1] = world.y; out[b + 2] = world.z;
    }
}

void ApplyPropertyValueFromDisplay(const PropertyTypeDescriptor& table, META_DATA* object,
    uint8_t fieldIndex, double newValue) {
    if (!object || fieldIndex >= table.fieldCount) return;
    // A read-only table (every Page2D one today) declares no setter. Refuse rather than crash, so
    // "read-only" is enforced at the lowest level and not only by the pane refusing to focus.
    if (!table.fields[fieldIndex].set) return;

    Placement3D* placement = PlacementForObject(table.objectType, object);
    const uint8_t group = PointGroupOfField(table, fieldIndex);
    // A scalar, or an unplaced object: the displayed value IS the stored value.
    if (group == kNoPointGroup || !placement || placement->IsIdentity()) {
        table.fields[fieldIndex].set(object, newValue);
        return;
    }

    const uint8_t b = table.pointGroupFirstField[group];
    // Take the point to world space, replace the one component the user edited, come back.
    DirectX::XMFLOAT3 world;
    DirectX::XMStoreFloat3(&world, placement->TransformPoint(DirectX::XMVectorSet(
        static_cast<float>(table.fields[b].get(object)),
        static_cast<float>(table.fields[b + 1].get(object)),
        static_cast<float>(table.fields[b + 2].get(object)), 1.0f)));
    float component[3] = { world.x, world.y, world.z };
    component[fieldIndex - b] = static_cast<float>(newValue);

    DirectX::XMFLOAT3 authored;
    DirectX::XMStoreFloat3(&authored, placement->InverseTransformPoint(
        DirectX::XMVectorSet(component[0], component[1], component[2], 1.0f)));
    // All three, not just the edited one: under a rotation each authored component depends on all
    // three world components, so writing one axis alone would skew the object.
    table.fields[b].set(object, authored.x);
    table.fields[b + 1].set(object, authored.y);
    table.fields[b + 2].set(object, authored.z);
}
