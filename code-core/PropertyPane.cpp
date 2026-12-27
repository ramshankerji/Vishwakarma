// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

// Thin O(1) central registry, validation, U2 snapshot builder, T2 snapshot publisher, and
// display/apply helpers for the right-side Properties Pane.
// Design document: website/content/software/propertiesPane.md
//
// Per Placement C, individual domain descriptor tables live in their owning domain .cpp files
// (डेटा-सामान्य-3D.cpp, डेटा-पाइप.cpp, डेटा-संरचना.cpp, डेटा-सामान्य-2D.cpp, ...). The three small
// logical container tables (FOLDER, PAGE2D, SCENE3D — declared in डेटा.h, which has no .cpp) live
// here beside the registry.

#include "PropertyPane.h"

// डेटा-सामान्य-3D.h defines _USE_MATH_DEFINES then declares its own `constexpr float M_PI`, which only
// compiles when <math.h> was already pulled in (via DirectXMath in डेटा.h) *before* that define.
#include "डेटा.h"
#include "डेटा-सामान्य-3D.h" // PlacementForObject
#include "डेटा-सामान्य-2D.h" // Cad2DLineType / Cad2DPrintThicknessMode for Page2D defaults

#include <algorithm>
#include <cmath>    // std::isfinite, std::floor
#include <cstring>  // std::memchr, std::memcpy, std::memset
#include <iterator> // std::size
#include <utility>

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
extern const PropertyTypeDescriptor kElbowPropertyTable;
extern const PropertyTypeDescriptor kTeePropertyTable;
extern const PropertyTypeDescriptor kFlangePropertyTable;
extern const PropertyTypeDescriptor kLineMemberPropertyTable;
extern const PropertyTypeDescriptor kLine2DPropertyTable;
extern const PropertyTypeDescriptor kPolyline2DPropertyTable;
extern const PropertyTypeDescriptor kPolygon2DPropertyTable;
extern const PropertyTypeDescriptor kCircle2DPropertyTable;
extern const PropertyTypeDescriptor kEllipse2DPropertyTable;
extern const PropertyTypeDescriptor kArc2DPropertyTable;
extern const PropertyTypeDescriptor kRectangle2DPropertyTable;
extern const PropertyTypeDescriptor kPoint2DPropertyTable;
extern const PropertyTypeDescriptor kText2DPropertyTable;
extern const PropertyTypeDescriptor kLayer2DPropertyTable;
extern const PropertyTypeDescriptor kDimension2DPropertyTable;
extern const PropertyTypeDescriptor kLeader2DPropertyTable;
extern const PropertyTypeDescriptor kHatch2DPropertyTable;
extern const PropertyTypeDescriptor kNurbs2DPropertyTable;
extern const PropertyTypeDescriptor kGrid2DPropertyTable;
extern const PropertyTypeDescriptor kRevCloud2DPropertyTable;
extern const PropertyTypeDescriptor kTable2DPropertyTable;
extern const PropertyTypeDescriptor kParagraph2DPropertyTable;
extern const PropertyTypeDescriptor kArray2DPropertyTable;

namespace {

void ReadFixedCString(const char* src, size_t capacity, std::string& out) {
    if (!src || capacity == 0) { out.clear(); return; }
    const void* term = std::memchr(src, '\0', capacity);
    const size_t len = term ? static_cast<size_t>(static_cast<const char*>(term) - src) : capacity;
    out.assign(src, len);
}

void WriteFixedCString(char* dst, size_t capacity, std::string_view src) {
    if (!dst || capacity == 0) return;
    std::memset(dst, 0, capacity);
    const size_t copyLen = (std::min)(src.size(), capacity - 1);
    if (copyLen > 0) std::memcpy(dst, src.data(), copyLen);
}

// Logical containers (FOLDER, PAGE2D, SCENE3D — declared in डेटा.h).
const PropertyFieldDescriptor kFolderFields[] = {
    { PropertyID::Name, UITextID::PropName, nullptr, nullptr,
        PropertyFieldKind::Utf8String, kNoMinLimit, kNoMaxLimit, nullptr, 0,
        [](const META_DATA* o, std::string& out) {
            const auto* f = static_cast<const FOLDER*>(o);
            ReadFixedCString(f->name, sizeof(f->name), out);
        },
        [](META_DATA* o, std::string_view v) {
            auto* f = static_cast<FOLDER*>(o);
            WriteFixedCString(f->name, sizeof(f->name), v);
        } },
    { PropertyID::ShortCode, UITextID::PropShortCode, nullptr, nullptr,
        PropertyFieldKind::Utf8String, kNoMinLimit, kNoMaxLimit, nullptr, 0,
        [](const META_DATA* o, std::string& out) {
            const auto* f = static_cast<const FOLDER*>(o);
            ReadFixedCString(f->shortCode, sizeof(f->shortCode), out);
        },
        [](META_DATA* o, std::string_view v) {
            auto* f = static_cast<FOLDER*>(o);
            WriteFixedCString(f->shortCode, sizeof(f->shortCode), v);
        } },
};

const PropertyEnumOption kPage2DThicknessModeOptions[] = {
    { static_cast<uint32_t>(Cad2DPrintThicknessMode::ModelComputerUnit), UITextID::PropWeightModeModel },
    { static_cast<uint32_t>(Cad2DPrintThicknessMode::ScreenPixel),       UITextID::PropWeightModePixel },
    { static_cast<uint32_t>(Cad2DPrintThicknessMode::PaperMM),           UITextID::PropWeightModePaperMM },
};
const PropertyEnumOption kPage2DLineTypeOptions[] = {
    { static_cast<uint32_t>(Cad2DLineType::Solid),   UITextID::PropLineTypeSolid },
    { static_cast<uint32_t>(Cad2DLineType::Dashed),  UITextID::PropLineTypeDashed },
    { static_cast<uint32_t>(Cad2DLineType::Center),  UITextID::PropLineTypeCenter },
    { static_cast<uint32_t>(Cad2DLineType::Hidden),  UITextID::PropLineTypeHidden },
    { static_cast<uint32_t>(Cad2DLineType::DashDot), UITextID::PropLineTypeDashDot },
    { static_cast<uint32_t>(Cad2DLineType::Dotted),  UITextID::PropLineTypeDotted },
    { static_cast<uint32_t>(Cad2DLineType::Phantom), UITextID::PropLineTypePhantom },
};

const PropertyFieldDescriptor kPage2DFields[] = {
    { PropertyID::Name, UITextID::PropName, nullptr, nullptr,
        PropertyFieldKind::Utf8String, kNoMinLimit, kNoMaxLimit, nullptr, 0,
        [](const META_DATA* o, std::string& out) {
            const auto* p = static_cast<const PAGE2D*>(o);
            ReadFixedCString(p->name, sizeof(p->name), out);
        },
        [](META_DATA* o, std::string_view v) {
            auto* p = static_cast<PAGE2D*>(o);
            WriteFixedCString(p->name, sizeof(p->name), v);
        } },
    { PropertyID::WidthMM, UITextID::PropWidthMM,
        [](const META_DATA* o) -> double { return static_cast<const PAGE2D*>(o)->widthMM; },
        [](META_DATA* o, double v) { static_cast<PAGE2D*>(o)->widthMM = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::HeightMM, UITextID::PropHeightMM,
        [](const META_DATA* o) -> double { return static_cast<const PAGE2D*>(o)->heightMM; },
        [](META_DATA* o, double v) { static_cast<PAGE2D*>(o)->heightMM = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::Color, UITextID::PropColor,
        [](const META_DATA* o) -> double { return static_cast<double>(Cad2DColorToABGR8(static_cast<const PAGE2D*>(o)->defaultColorRGBA12)); },
        [](META_DATA* o, double v) { static_cast<PAGE2D*>(o)->defaultColorRGBA12 = Cad2DColorFromABGR8(static_cast<uint32_t>(v)); },
        PropertyFieldKind::ColorABGR, 0.0, 4294967295.0 },
    { PropertyID::LineType, UITextID::PropLineType,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const PAGE2D*>(o)->defaultLineType); },
        [](META_DATA* o, double v) { static_cast<PAGE2D*>(o)->defaultLineType = static_cast<uint8_t>(v <= 6.0 ? v : 0.0); },
        PropertyFieldKind::Enum, 0.0, 6.0, kPage2DLineTypeOptions, static_cast<uint8_t>(std::size(kPage2DLineTypeOptions)) },
    { PropertyID::LineWeight, UITextID::PropLineWeight,
        [](const META_DATA* o) -> double { return static_cast<const PAGE2D*>(o)->defaultPrintThickness; },
        [](META_DATA* o, double v) { static_cast<PAGE2D*>(o)->defaultPrintThickness = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::LineWeightMode, UITextID::PropLineWeightMode,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const PAGE2D*>(o)->defaultPrintThicknessMode); },
        [](META_DATA* o, double v) { static_cast<PAGE2D*>(o)->defaultPrintThicknessMode = static_cast<uint8_t>(v <= 2.0 ? v : 2.0); },
        PropertyFieldKind::Enum, 0.0, 2.0, kPage2DThicknessModeOptions, static_cast<uint8_t>(std::size(kPage2DThicknessModeOptions)) },
};

const PropertyFieldDescriptor kScene3DFields[] = {
    { PropertyID::Name, UITextID::PropName, nullptr, nullptr,
        PropertyFieldKind::Utf8String, kNoMinLimit, kNoMaxLimit, nullptr, 0,
        [](const META_DATA* o, std::string& out) {
            const auto* s = static_cast<const SCENE3D*>(o);
            ReadFixedCString(s->name, sizeof(s->name), out);
        },
        [](META_DATA* o, std::string_view v) {
            auto* s = static_cast<SCENE3D*>(o);
            WriteFixedCString(s->name, sizeof(s->name), v);
        } },
};

const PropertyTypeDescriptor kFolderPropertyTable = {
    ObjectType::Folder, kFolderFields, static_cast<uint8_t>(std::size(kFolderFields)), nullptr, { 0, 0 }, 0
};
const PropertyTypeDescriptor kPage2DPropertyTable = {
    ObjectType::Page2D, kPage2DFields, static_cast<uint8_t>(std::size(kPage2DFields)), nullptr, { 0, 0 }, 0
};
const PropertyTypeDescriptor kScene3DPropertyTable = {
    ObjectType::Scene3D, kScene3DFields, static_cast<uint8_t>(std::size(kScene3DFields)), nullptr, { 0, 0 }, 0
};

const PropertyTypeDescriptor* const kPropertyTableRegistry[] = {
    &kSpherePropertyTable,
    &kCylinderPropertyTable,
    &kConePropertyTable,
    &kTorusPropertyTable,
    &kEllipsoidPropertyTable,
    &kPipePropertyTable,
    &kFrustumOfConePropertyTable,
    &kCuboidPropertyTable,
    &kElbowPropertyTable,
    &kTeePropertyTable,
    &kFlangePropertyTable,
    &kLineMemberPropertyTable,
    &kLine2DPropertyTable,
    &kPolyline2DPropertyTable,
    &kPolygon2DPropertyTable,
    &kCircle2DPropertyTable,
    &kEllipse2DPropertyTable,
    &kArc2DPropertyTable,
    &kRectangle2DPropertyTable,
    &kPoint2DPropertyTable,
    &kText2DPropertyTable,
    &kLayer2DPropertyTable,
    &kDimension2DPropertyTable,
    &kLeader2DPropertyTable,
    &kHatch2DPropertyTable,
    &kNurbs2DPropertyTable,
    &kGrid2DPropertyTable,
    &kRevCloud2DPropertyTable,
    &kTable2DPropertyTable,
    &kParagraph2DPropertyTable,
    &kArray2DPropertyTable,
    &kFolderPropertyTable,
    &kPage2DPropertyTable,
    &kScene3DPropertyTable,
};

// Which point triple a field belongs to, or kNoPointGroup when it is a scalar.
uint8_t PointGroupOfField(const PropertyTypeDescriptor& table, uint8_t fieldIndex) {
    for (uint8_t g = 0; g < table.pointGroupCount && g < kMaxPointGroups; ++g) {
        const uint8_t first = table.pointGroupFirstField[g];
        if (fieldIndex >= first && fieldIndex < static_cast<uint8_t>(first + 3)) return g;
    }
    return kNoPointGroup;
}

bool NumericValuesEqual(PropertyFieldKind kind, double a, double b) {
    if (kind == PropertyFieldKind::Float) {
        return static_cast<float>(a) == static_cast<float>(b);
    }
    if (kind == PropertyFieldKind::Int || kind == PropertyFieldKind::Uint ||
        kind == PropertyFieldKind::Enum || kind == PropertyFieldKind::ColorABGR ||
        kind == PropertyFieldKind::Bool) {
        return static_cast<int64_t>(a) == static_cast<int64_t>(b);
    }
    return a == b;
}

// Helper: evaluate one row across a list of targets (short-circuits on first mismatch => "<varies>").
PropertyPaneRowSnapshot AggregateRowAcrossTargets(PropertyID propID,
    const PropertyFieldDescriptor& referenceDesc,
    const std::vector<PropertySelectionTarget>& targets) {
    PropertyPaneRowSnapshot row;
    row.propertyID = propID;
    row.labelStringID = referenceDesc.labelStringID;
    row.kind = referenceDesc.kind;
    row.enumOptions = referenceDesc.enumOptions;
    row.enumOptionCount = referenceDesc.enumOptionCount;
    row.isReadOnly = !referenceDesc.IsWritable();
    row.isMixed = false;
    row.isSet = true;

    bool haveFirst = false;
    bool firstSet = true;
    double firstNum = 0.0;
    std::string firstStr;
    std::string curStr;
    double vals[kMaxPropertyFieldsPerType];

    for (const PropertySelectionTarget& t : targets) {
        const PropertyTypeDescriptor* tbl = FindPropertyTable(t.objectType);
        if (!tbl) continue;
        const uint8_t idx = FindFieldIndexByPropertyID(*tbl, propID);
        if (idx == kInvalidPropertyFieldIndex) continue;
        const PropertyFieldDescriptor& fd = tbl->fields[idx];

        if (!fd.IsWritable()) row.isReadOnly = true;

        const bool curSet = fd.isSet ? fd.isSet(t.object) : true;
        if (!haveFirst) {
            haveFirst = true;
            firstSet = curSet;
            row.isSet = curSet;
            if (curSet) {
                if (fd.kind == PropertyFieldKind::Utf8String) {
                    if (fd.getString) fd.getString(t.object, firstStr);
                    row.stringValue = firstStr;
                } else {
                    if (tbl->pointGroupCount > 0) {
                        ReadPropertyValuesForDisplay(*tbl, t.object, vals);
                        firstNum = vals[idx];
                    } else {
                        firstNum = fd.get ? fd.get(t.object) : 0.0;
                    }
                    row.numericValue = firstNum;
                }
            }
            continue;
        }

        if (curSet != firstSet) {
            row.isMixed = true;
            row.isSet = true;
            row.stringValue.clear();
            break; // Short-circuit on first mismatch.
        }
        if (!curSet) continue;

        if (fd.kind == PropertyFieldKind::Utf8String) {
            curStr.clear();
            if (fd.getString) fd.getString(t.object, curStr);
            if (curStr != firstStr) {
                row.isMixed = true;
                row.stringValue.clear();
                break;
            }
        } else {
            double curNum = 0.0;
            if (tbl->pointGroupCount > 0) {
                ReadPropertyValuesForDisplay(*tbl, t.object, vals);
                curNum = vals[idx];
            } else {
                curNum = fd.get ? fd.get(t.object) : 0.0;
            }
            if (!NumericValuesEqual(fd.kind, curNum, firstNum)) {
                row.isMixed = true;
                break;
            }
        }
    }

    return row;
}

} // namespace

const PropertyTypeDescriptor* FindPropertyTable(ObjectType objectType) {
    // O(1) direct-indexed lookup table built once on first call (scales cleanly to 1,000+ types).
    constexpr size_t kMaxFastObjectType = 64;
    static const PropertyTypeDescriptor* const* const sFastTable = []() {
        static const PropertyTypeDescriptor* table[kMaxFastObjectType] = {};
        for (size_t i = 0; i < std::size(kPropertyTableRegistry); ++i) {
            const uint32_t idx = static_cast<uint32_t>(kPropertyTableRegistry[i]->objectType);
            if (idx < kMaxFastObjectType) table[idx] = kPropertyTableRegistry[i];
        }
        return table;
    }();
    const uint32_t idx = static_cast<uint32_t>(objectType);
    if (idx < kMaxFastObjectType) return sFastTable[idx];
    for (size_t i = 0; i < std::size(kPropertyTableRegistry); ++i) {
        if (kPropertyTableRegistry[i]->objectType == objectType) return kPropertyTableRegistry[i];
    }
    return nullptr;
}

uint8_t FindFieldIndexByPropertyID(const PropertyTypeDescriptor& table, PropertyID propertyID) {
    if (propertyID == PropertyID::None) return kInvalidPropertyFieldIndex;
    for (uint8_t i = 0; i < table.fieldCount; ++i) {
        if (table.fields[i].propertyID == propertyID) return i;
    }
    return kInvalidPropertyFieldIndex;
}

bool ValidatePropertyEdit(const PropertyTypeDescriptor& table, const double* values, uint8_t count,
    uint8_t editIndex, double newValue) {
    if (editIndex >= table.fieldCount) return false;
    if (!std::isfinite(newValue)) return false;
    const PropertyFieldDescriptor& fd = table.fields[editIndex];
    if (fd.kind == PropertyFieldKind::Utf8String) return false;
    if (newValue < fd.minValue || newValue > fd.maxValue) return false;

    if (fd.kind == PropertyFieldKind::Int || fd.kind == PropertyFieldKind::Uint) {
        if (std::floor(newValue) != newValue) return false;
    } else if (fd.kind == PropertyFieldKind::Bool) {
        if (newValue != 0.0 && newValue != 1.0) return false;
    } else if (fd.kind == PropertyFieldKind::Enum && fd.enumOptions && fd.enumOptionCount > 0) {
        if (std::floor(newValue) != newValue || newValue < 0.0) return false;
        const uint32_t v = static_cast<uint32_t>(newValue);
        bool found = false;
        for (uint8_t i = 0; i < fd.enumOptionCount; ++i) {
            if (fd.enumOptions[i].value == v) { found = true; break; }
        }
        if (!found) return false;
    }

    if (table.validateCrossField && !table.validateCrossField(values, count, editIndex, newValue)) {
        return false;
    }
    return true;
}

bool ValidatePropertyStringEdit(const PropertyTypeDescriptor& table, uint8_t editIndex,
    std::string_view newValue) {
    if (editIndex >= table.fieldCount) return false;
    const PropertyFieldDescriptor& fd = table.fields[editIndex];
    if (fd.kind != PropertyFieldKind::Utf8String || !fd.setString) return false;
    // Text2D empty strings fail storage decode (and logical names must not be empty).
    if (fd.propertyID == PropertyID::TextContent || fd.propertyID == PropertyID::Name) {
        if (newValue.empty()) return false;
    }
    if (newValue.size() > 1024) return false;
    return true;
}

void ReadPropertyValuesRaw(const PropertyTypeDescriptor& table, const META_DATA* object, double* out) {
    if (!object || !out) return;
    for (uint8_t i = 0; i < table.fieldCount; ++i) {
        out[i] = table.fields[i].get ? table.fields[i].get(object) : 0.0;
    }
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

void BuildPropertyPaneSnapshot(const std::vector<PropertySelectionTarget>& targets,
    uint64_t selectionSignature, bool is2DView, PropertyPaneSnapshot& outSnapshot) {
    outSnapshot.selectionSignature = selectionSignature;
    outSnapshot.totalSelectedCount = targets.size();
    outSnapshot.singleObjectId = 0;
    outSnapshot.singleObjectType = ObjectType::Unknown;
    outSnapshot.is2DView = is2DView;
    outSnapshot.sections.clear();

    if (targets.empty()) return;

    // Single object selected: one flat section with all its descriptor fields.
    if (targets.size() == 1) {
        const PropertySelectionTarget& t = targets[0];
        outSnapshot.singleObjectId = t.object ? t.object->memoryID : 0;
        outSnapshot.singleObjectType = t.objectType;
        const PropertyTypeDescriptor* tbl = FindPropertyTable(t.objectType);
        if (!tbl) return;

        PropertyPaneSectionSnapshot sec;
        sec.isCommonSection = false;
        sec.scopeObjectType = t.objectType;
        sec.objectCount = 1;
        sec.defaultCollapsed = false;
        sec.rows.reserve(tbl->fieldCount);

        double vals[kMaxPropertyFieldsPerType] = {};
        if (tbl->pointGroupCount > 0) {
            ReadPropertyValuesForDisplay(*tbl, t.object, vals);
        } else {
            ReadPropertyValuesRaw(*tbl, t.object, vals);
        }

        for (uint8_t i = 0; i < tbl->fieldCount; ++i) {
            const PropertyFieldDescriptor& fd = tbl->fields[i];
            if (fd.isVisible && !fd.isVisible(t.object)) continue;
            PropertyPaneRowSnapshot row;
            row.propertyID = fd.propertyID;
            row.labelStringID = fd.labelStringID;
            row.kind = fd.kind;
            row.isReadOnly = !fd.IsWritable();
            row.isMixed = false;
            row.isSet = fd.isSet ? fd.isSet(t.object) : true;
            row.enumOptions = fd.enumOptions;
            row.enumOptionCount = fd.enumOptionCount;
            if (row.isSet) {
                if (fd.kind == PropertyFieldKind::Utf8String) {
                    if (fd.getString) fd.getString(t.object, row.stringValue);
                } else {
                    row.numericValue = vals[i];
                }
            }
            sec.rows.push_back(std::move(row));
        }
        outSnapshot.sections.push_back(std::move(sec));
        return;
    }

    // Multi-selection (Option U2): group selected targets by ObjectType in first-seen order.
    struct TypeGroup {
        ObjectType objectType = ObjectType::Unknown;
        const PropertyTypeDescriptor* table = nullptr;
        std::vector<PropertySelectionTarget> members;
    };
    std::vector<TypeGroup> groups;
    for (const PropertySelectionTarget& t : targets) {
        TypeGroup* found = nullptr;
        for (TypeGroup& g : groups) {
            if (g.objectType == t.objectType) { found = &g; break; }
        }
        if (!found) {
            groups.push_back({ t.objectType, FindPropertyTable(t.objectType), {} });
            found = &groups.back();
        }
        found->members.push_back(t);
    }

    // Homogeneous multi-selection (all objects share one ObjectType): single section with "<varies>".
    if (groups.size() == 1) {
        const TypeGroup& g = groups[0];
        if (!g.table) return;
        PropertyPaneSectionSnapshot sec;
        sec.isCommonSection = false;
        sec.scopeObjectType = g.objectType;
        sec.objectCount = g.members.size();
        sec.defaultCollapsed = false;
        sec.rows.reserve(g.table->fieldCount);
        for (uint8_t i = 0; i < g.table->fieldCount; ++i) {
            const PropertyFieldDescriptor& fd = g.table->fields[i];
            if (fd.isVisible) {
                bool allVisible = true;
                for (const PropertySelectionTarget& m : g.members) {
                    if (!fd.isVisible(m.object)) { allVisible = false; break; }
                }
                if (!allVisible) continue;
            }
            sec.rows.push_back(AggregateRowAcrossTargets(fd.propertyID, fd, g.members));
        }
        outSnapshot.sections.push_back(std::move(sec));
        return;
    }

    // Heterogeneous multi-selection: compute Common PropertyID intersection across ALL types.
    std::vector<PropertyID> commonIds;
    bool allHaveTables = true;
    for (const TypeGroup& g : groups) {
        if (!g.table) { allHaveTables = false; break; }
    }
    if (allHaveTables && !groups.empty() && groups[0].table) {
        const PropertyTypeDescriptor& firstTable = *groups[0].table;
        for (uint8_t i = 0; i < firstTable.fieldCount; ++i) {
            const PropertyFieldDescriptor& fd = firstTable.fields[i];
            if (fd.propertyID == PropertyID::None) continue;
            bool inAll = true;
            if (fd.isVisible) {
                for (const PropertySelectionTarget& m : groups[0].members) {
                    if (!fd.isVisible(m.object)) { inAll = false; break; }
                }
            }
            for (size_t gi = 1; inAll && gi < groups.size(); ++gi) {
                const uint8_t idx = FindFieldIndexByPropertyID(*groups[gi].table, fd.propertyID);
                if (idx == kInvalidPropertyFieldIndex || groups[gi].table->fields[idx].kind != fd.kind) {
                    inAll = false;
                    break;
                }
                const PropertyFieldDescriptor& otherFd = groups[gi].table->fields[idx];
                if (otherFd.isVisible) {
                    for (const PropertySelectionTarget& m : groups[gi].members) {
                        if (!otherFd.isVisible(m.object)) { inAll = false; break; }
                    }
                }
            }
            if (inAll) commonIds.push_back(fd.propertyID);
        }
    }

    // 1. Common section on top (editable together across all selected objects).
    if (!commonIds.empty()) {
        PropertyPaneSectionSnapshot commonSec;
        commonSec.isCommonSection = true;
        commonSec.scopeObjectType = ObjectType::Unknown; // Unknown = apply to ALL selected objects.
        commonSec.objectCount = targets.size();
        commonSec.defaultCollapsed = false;
        commonSec.rows.reserve(commonIds.size());
        for (PropertyID pid : commonIds) {
            const uint8_t idx = FindFieldIndexByPropertyID(*groups[0].table, pid);
            if (idx == kInvalidPropertyFieldIndex) continue;
            commonSec.rows.push_back(AggregateRowAcrossTargets(pid, groups[0].table->fields[idx], targets));
        }
        outSnapshot.sections.push_back(std::move(commonSec));
    }

    // 2. Per-type collapsible sections below (remaining non-common fields per type).
    const bool collapseByDefault = groups.size() > 3;
    for (const TypeGroup& g : groups) {
        if (!g.table) continue;
        PropertyPaneSectionSnapshot typeSec;
        typeSec.isCommonSection = false;
        typeSec.scopeObjectType = g.objectType;
        typeSec.objectCount = g.members.size();
        typeSec.defaultCollapsed = collapseByDefault;
        for (uint8_t i = 0; i < g.table->fieldCount; ++i) {
            const PropertyFieldDescriptor& fd = g.table->fields[i];
            const bool isCommon = std::find(commonIds.begin(), commonIds.end(), fd.propertyID) != commonIds.end();
            if (isCommon) continue; // Already editable in the Common section above.
            if (fd.isVisible) {
                bool allVisible = true;
                for (const PropertySelectionTarget& m : g.members) {
                    if (!fd.isVisible(m.object)) { allVisible = false; break; }
                }
                if (!allVisible) continue;
            }
            typeSec.rows.push_back(AggregateRowAcrossTargets(fd.propertyID, fd, g.members));
        }
        if (!typeSec.rows.empty()) {
            outSnapshot.sections.push_back(std::move(typeSec));
        }
    }
}

void PublishPropertyPaneSnapshot(PropertyPaneSnapshotChannel& channel,
    PropertyPaneSnapshot&& snapshot) {
    const uint64_t nextVer = channel.publishedVersion.load(std::memory_order_relaxed) + 1ULL;
    snapshot.snapshotVersion = nextVer;
    {
        std::lock_guard<std::mutex> lock(channel.swapMutex);
        channel.published = std::move(snapshot);
    }
    channel.publishedVersion.store(nextVer, std::memory_order_release);
}

bool ReadPublishedPropertySnapshot(PropertyPaneSnapshotChannel& channel,
    PropertyPaneSnapshot& outCached) {
    const uint64_t latestVer = channel.publishedVersion.load(std::memory_order_acquire);
    if (latestVer == outCached.snapshotVersion) return false; // Zero locks on steady-state frames.
    std::lock_guard<std::mutex> lock(channel.swapMutex);
    outCached = channel.published;
    return true;
}

void PushPropertyEditCommand(PropertyPaneSnapshotChannel& channel, PropertyEditCommand cmd) {
    std::lock_guard<std::mutex> lock(channel.commandMutex);
    channel.commandQueue.push_back(std::move(cmd));
}

void DrainPropertyEditCommands(PropertyPaneSnapshotChannel& channel,
    std::deque<PropertyEditCommand>& outCommands) {
    outCommands.clear();
    std::lock_guard<std::mutex> lock(channel.commandMutex);
    outCommands.swap(channel.commandQueue);
}
