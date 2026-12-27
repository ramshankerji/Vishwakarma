// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// Compile-time descriptor tables, T2 double-buffered snapshot channel, and U2 multi-selection
// contracts for the right-side object properties pane.
// Design document: website/content/software/propertiesPane.md
//
// Architecture invariants:
// - Option P2: Every persisted system property has a permanent global uint32_t PropertyID
//   (PropertyID.h). Zero per-instance RAM cost: PropertyID lives strictly in static tables.
// - Option D1 + Placement C: Compile-time descriptor tables (no templates, no virtuals, no
//   offsetof) live in their owning domain .cpp files; PropertyPane.cpp is a thin O(1) registry.
// - Option T2: Engineering thread builds and publishes PropertyPaneSnapshot; render thread reads
//   the published snapshot without ever acquiring storageObjectsMutex.
// - Option U2: Multi-selection exposes a Common section (PropertyID intersection) on top plus
//   collapsible Per-Type sections below; batch edits use partial-apply inside one Undo txn.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "CommonNamedNumbers.h"                // VishwakarmaStorage::ObjectType
#include "PropertyID.h"                        // PropertyID (global semantic property registry)
#include "UserInterfaceTranslationCompiled.h"  // UITextID

struct META_DATA; // Base of all 3D, 2D, and Logical arena objects.

inline constexpr double  kNoMinLimit  = -std::numeric_limits<double>::infinity();
inline constexpr double  kNoMaxLimit  =  std::numeric_limits<double>::infinity();
inline constexpr double  kMinPositive =  1.0e-9; // Strictly positive lower bound for radii/diameters.
inline constexpr uint8_t kMaxPropertyFieldsPerType = 24;
inline constexpr uint8_t kInvalidPropertyFieldIndex = 0xFF;

/* Field display/edit kind. Numeric/Bool/Enum/ColorABGR traffic in `double` (53 exact mantissa bits:
lossless for Page2D mm doubles, 3D floats, uint32 colors/enums, and IDs up to 2^53). `Float` formats
through static_cast<float> so float32-backed 3D fields never print noise digits. `Utf8String` uses
the trailing getString/setString hooks. */
enum class PropertyFieldKind : uint8_t {
    Real,       // IEEE double (2D coordinates / radii)
    Float,      // IEEE float (3D coordinates / radii)
    Int,        // Signed integer
    Uint,       // Unsigned integer
    Bool,       // 0.0 / 1.0 toggle
    Enum,       // Discrete uint32 option list (enumOptions / enumOptionCount)
    ColorABGR,  // Packed uint32 ABGR color (edited as #RRGGBB)
    Utf8String, // UTF-8 string (getString / setString)
};

struct PropertyEnumOption {
    uint32_t value;
    UITextID labelStringID;
};

struct PropertyFieldDescriptor {
    PropertyID propertyID;                // Global semantic ID (PropertyID.h); None (0) = RAM-only/derived.
    UITextID   labelStringID;             // Localized UI label.
    double (*get)(const META_DATA*);      // Raw stored numeric getter (nullptr for Utf8String).
    void   (*set)(META_DATA*, double);    // Engineering thread only; nullptr = read-only.
    PropertyFieldKind kind;
    double     minValue = kNoMinLimit;    // Inclusive numeric lower bound.
    double     maxValue = kNoMaxLimit;    // Inclusive numeric upper bound.
    const PropertyEnumOption* enumOptions = nullptr;
    uint8_t    enumOptionCount = 0;
    void (*getString)(const META_DATA*, std::string& out) = nullptr;
    void (*setString)(META_DATA*, std::string_view value) = nullptr;
    // Optional64 presence hooks (nullptr = always present / mandatory field).
    bool (*isSet)(const META_DATA*) = nullptr;
    void (*unset)(META_DATA*) = nullptr;
    // Conditional visibility hook (nullptr = always visible). Used when an object's active
    // geometry representation determines which fields apply (e.g. Rectangle2D controlPointType).
    bool (*isVisible)(const META_DATA*) = nullptr;

    bool IsWritable() const { return set != nullptr || setString != nullptr; }
};

constexpr uint8_t kMaxPointGroups = 2;
constexpr uint8_t kNoPointGroup = 0xFF;

struct PropertyTypeDescriptor {
    VishwakarmaStorage::ObjectType objectType;
    const PropertyFieldDescriptor* fields;
    uint8_t fieldCount;
    // Optional cross-field rule (nullptr if none) over the post-edit field-value array.
    bool (*validateCrossField)(const double* values, uint8_t count, uint8_t editIndex, double newValue);
    // Point triples [first, first + 3) in AUTHORED space converted to/from WORLD space for 3D objects.
    uint8_t pointGroupFirstField[kMaxPointGroups];
    uint8_t pointGroupCount;
};

// O(1) lookup by ObjectType, or nullptr for types with no property table.
const PropertyTypeDescriptor* FindPropertyTable(VishwakarmaStorage::ObjectType objectType);

// Returns 0-based index into table.fields for propertyID, or kInvalidPropertyFieldIndex if absent.
uint8_t FindFieldIndexByPropertyID(const PropertyTypeDescriptor& table, PropertyID propertyID);

// Authoritative validation for numeric/enum/bool/color edits (engineering thread).
bool ValidatePropertyEdit(const PropertyTypeDescriptor& table, const double* values, uint8_t count,
    uint8_t editIndex, double newValue);

// Authoritative validation for string edits (rejects empty Text2D content, etc.).
bool ValidatePropertyStringEdit(const PropertyTypeDescriptor& table, uint8_t editIndex,
    std::string_view newValue);

// Raw accessor read (2D / Logical) and 3D authored <-> world display conversions.
void ReadPropertyValuesRaw(const PropertyTypeDescriptor& table, const META_DATA* object, double* out);
void ReadPropertyValuesForDisplay(const PropertyTypeDescriptor& table, const META_DATA* object,
    double* out);
void ApplyPropertyValueFromDisplay(const PropertyTypeDescriptor& table, META_DATA* object,
    uint8_t fieldIndex, double newValue);

// ---- T2 Double-Buffered Snapshot & Engineering-Thread Draft Validation Channel -----------------

enum class PropertyDraftStatus : uint8_t {
    None = 0,         // Idle / no verdict yet
    AllValid = 1,     // Every target object accepts the draft value (Normal/Accent)
    PartialValid = 2, // Some targets accept, some will be skipped (Yellow background)
    AllInvalid = 3,   // Zero targets accept the draft value (Red background)
};

struct PropertyDraftVerdict {
    uint32_t seq = 0;
    PropertyDraftStatus status = PropertyDraftStatus::None;
    uint16_t validCount = 0;
    uint16_t totalCount = 0;
};

inline uint64_t PackPropertyDraftVerdict(const PropertyDraftVerdict& v) {
    const uint64_t vc = v.validCount > 16383u ? 16383u : v.validCount;
    const uint64_t tc = v.totalCount > 16383u ? 16383u : v.totalCount;
    return static_cast<uint64_t>(v.seq) |
        (static_cast<uint64_t>(static_cast<uint8_t>(v.status) & 0x0Fu) << 32) |
        (vc << 36) | (tc << 50);
}

inline PropertyDraftVerdict UnpackPropertyDraftVerdict(uint64_t packed) {
    PropertyDraftVerdict v;
    v.seq = static_cast<uint32_t>(packed & 0xFFFFFFFFULL);
    v.status = static_cast<PropertyDraftStatus>((packed >> 32) & 0x0Fu);
    v.validCount = static_cast<uint16_t>((packed >> 36) & 0x3FFFu);
    v.totalCount = static_cast<uint16_t>((packed >> 50) & 0x3FFFu);
    return v;
}

struct PropertyPaneRowSnapshot {
    PropertyID propertyID = PropertyID::None;
    UITextID   labelStringID = static_cast<UITextID>(0);
    PropertyFieldKind kind = PropertyFieldKind::Real;
    bool isReadOnly = false;
    bool isMixed = false;    // true => differing values across selection ("<varies>")
    bool isSet = true;       // false => Optional64 unset ("<unset>")
    double numericValue = 0.0;
    std::string stringValue; // Used when kind == Utf8String && !isMixed && isSet
    const PropertyEnumOption* enumOptions = nullptr;
    uint8_t enumOptionCount = 0;
};

struct PropertyPaneSectionSnapshot {
    bool isCommonSection = false;
    VishwakarmaStorage::ObjectType scopeObjectType = VishwakarmaStorage::ObjectType::Unknown;
    size_t objectCount = 0;
    bool defaultCollapsed = false; // Auto-collapse per-type sections when > 3 distinct types selected.
    std::vector<PropertyPaneRowSnapshot> rows;
};

struct PropertyPaneSnapshot {
    uint64_t snapshotVersion = 0;
    uint64_t selectionSignature = 0;
    size_t   totalSelectedCount = 0;
    uint64_t singleObjectId = 0;
    VishwakarmaStorage::ObjectType singleObjectType = VishwakarmaStorage::ObjectType::Unknown;
    bool     is2DView = false;
    std::vector<PropertyPaneSectionSnapshot> sections;
};

// One edit commit or live draft validation request sent from UI/render thread -> engineering thread.
struct PropertyEditCommand {
    bool isDraft = false;          // false = commit, true = draft validation only (no mutation)
    bool isStringValue = false;    // false = numericValue, true = stringValue
    uint32_t draftSeq = 0;
    PropertyID propertyID = PropertyID::None;
    VishwakarmaStorage::ObjectType scopeObjectType = VishwakarmaStorage::ObjectType::Unknown;
    uint64_t expectedSingleObjectId = 0; // Guard for single-object edits (0 for multi-selection)
    double numericValue = 0.0;
    std::string stringValue;
};

// Per-tab T2 channel owned by DATASETTAB (via unique_ptr so DATASETTAB remains movable).
// Render thread reads `publishedVersion` lock-free and only acquires `swapMutex` on version change,
// never touching `storageObjectsMutex`.
struct PropertyPaneSnapshotChannel {
    std::atomic<uint64_t> publishedVersion{ 0 };
    std::mutex swapMutex;
    PropertyPaneSnapshot published;

    // UI -> Engineering property edit & draft validation queue.
    std::mutex commandMutex;
    std::deque<PropertyEditCommand> commandQueue;

    // Engineering -> UI lock-free draft validation verdict.
    std::atomic<uint64_t> draftVerdictPacked{ 0 };

    // Engineering-thread-only dirty tracking (never accessed by render threads).
    uint64_t lastSelectionSignature = 0;
    uint64_t lastDataVersionDigest = 0;
    bool     lastWas2DView = false;
    bool     hasPublishedOnce = false;
};

// Entry in the target list handed to BuildPropertyPaneSnapshot on the engineering thread.
struct PropertySelectionTarget {
    VishwakarmaStorage::ObjectType objectType = VishwakarmaStorage::ObjectType::Unknown;
    const META_DATA* object = nullptr;
};

// Builds a complete U2 PropertyPaneSnapshot from the resolved selection targets (engineering thread).
void BuildPropertyPaneSnapshot(const std::vector<PropertySelectionTarget>& targets,
    uint64_t selectionSignature, bool is2DView, PropertyPaneSnapshot& outSnapshot);

// Publishes a newly built snapshot into the tab's T2 channel (engineering thread).
void PublishPropertyPaneSnapshot(PropertyPaneSnapshotChannel& channel,
    PropertyPaneSnapshot&& snapshot);

// Render-thread read: returns true if `outCached` was updated to a newer snapshot version.
// Takes ZERO locks when nothing changed since the last frame.
bool ReadPublishedPropertySnapshot(PropertyPaneSnapshotChannel& channel,
    PropertyPaneSnapshot& outCached);

// Thread-safe enqueue from UI/render thread to engineering thread.
void PushPropertyEditCommand(PropertyPaneSnapshotChannel& channel, PropertyEditCommand cmd);

// Drains all queued commands into `outCommands` (engineering thread).
void DrainPropertyEditCommands(PropertyPaneSnapshotChannel& channel,
    std::deque<PropertyEditCommand>& outCommands);
