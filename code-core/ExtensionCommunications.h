// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// All extension-related host code lives in this single translation unit:
// worker process lifecycle, IPC wire protocol, message validation, and the
// sole dispatch path into the Engineering thread. No other file talks to
// extension workers. Design: website/content/software/extensions.md
//
// MVP status: the worker runs as a plain python.exe process (no AppContainer
// sandbox yet); AppContainer + Job Object hardening is the next step.

#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct DATASETTAB;

namespace ExtensionCommunications {

struct ImportedNode {
    uint32_t id = 0;
    float x = 0, y = 0, z = 0; // SI meters, model global axes.
};

struct ImportedMember {
    uint32_t id = 0;
    uint32_t startNodeId = 0;
    uint32_t endNodeId = 0;
    // Vishwakarma catalog designation, already mapped from the STAAD name by the
    // worker (profile_mapping.py). Empty = unmapped; drawn as a placeholder pipe.
    std::string profileDesignation;
    // Parametric-family section dimensions (PRIS YD/ZD), SI meters; 0 = unset.
    double userParameter1 = 0.0;
    double userParameter2 = 0.0;
};

struct ImportedStructuralModel {
    std::wstring sourceFile;
    std::vector<ImportedNode> nodes;
    std::vector<ImportedMember> members;
};

// Optional visual style on any imported 2D element (when hasStyle == false, host
// falls back to black, layer 0, ScreenPixel 1.0, Solid, ByUser).
struct ImportedPage2DStyle {
    bool hasStyle = false;
    bool hasColor = false;
    uint32_t colorABGR = 0xFF000000u;
    uint32_t layerKey = 0;            // References ImportedPage2DLayer::key (0 = default layer 0).
    uint32_t propertyMode = 0;        // Packed Cad2DPropertySource bits.
    uint8_t lineType = 0;             // Cad2DLineType (0..6).
    float printThickness = 1.0f;
    uint8_t printThicknessMode = 1;   // Cad2DPrintThicknessMode (1 = ScreenPixel).
};

struct ImportedPage2DLayer {
    uint32_t key = 0;                 // Worker-local non-zero key.
    std::string nameUtf8;
    uint32_t colorABGR = 0xFF000000u;
    uint8_t lineType = 0;
    float printThickness = 0.25f;
    uint8_t printThicknessMode = 2;   // PaperMM
    bool isVisible = true;
    bool isLocked = false;
};

// 2D elements produced by the DXF importer, destined for the currently open
// Page2D container. Coordinates/sizes are Page2D ComputerUnits.
struct ImportedPage2DLine {
    double x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    ImportedPage2DStyle style;
};

struct ImportedPage2DText {
    double x = 0, y = 0;
    float heightCU = 3.5f;
    float rotationRadians = 0.0f;
    uint32_t justification = 4; // Cad2DTextJustification numeric value (0..8).
    std::string textUtf8;
    ImportedPage2DStyle style;
};

struct ImportedPage2DPolygon {
    double centerX = 0, centerY = 0, radius = 0;
    uint32_t segmentCount = 4;
    double rotationDegrees = 0.0;
    ImportedPage2DStyle style;
};

struct ImportedPage2DPoint {
    double x = 0, y = 0;
};

struct ImportedPage2DPolyline {
    std::vector<ImportedPage2DPoint> points;
    bool isClosed = false;
    ImportedPage2DStyle style;
};

struct ImportedPage2DCircle {
    double centerX = 0, centerY = 0, radius = 0;
    ImportedPage2DStyle style;
};

struct ImportedPage2DArc {
    double centerX = 0, centerY = 0;
    double radiusX = 0, radiusY = 0;
    double rotationRadians = 0;
    double startX = 0, startY = 0;
    double endX = 0, endY = 0;
    ImportedPage2DStyle style;
};

struct ImportedPage2DEllipse {
    double centerX = 0, centerY = 0;
    double radiusX = 0, radiusY = 0;
    double rotationRadians = 0;
    ImportedPage2DStyle style;
};

struct ImportedPage2DPointEntity {
    double x = 0, y = 0;
    float sizePx = 5.0f;
    ImportedPage2DStyle style;
};

struct ImportedPage2DLeader {
    std::vector<ImportedPage2DPoint> points;
    std::string textUtf8;
    float textHeightCU = 3.5f;
    float arrowSizeCU = 2.5f;
    ImportedPage2DStyle style;
};

struct ImportedPage2DHatch {
    std::vector<std::vector<ImportedPage2DPoint>> loops;
    double originX = 0, originY = 0;
    uint16_t pattern = 0;
    float patternScale = 1.0f;
    float patternAngleDeg = 0.0f;
    ImportedPage2DStyle style;
};

struct ImportedPage2DNurbsControlPoint {
    double x = 0, y = 0, weight = 1.0;
};

struct ImportedPage2DNurbs {
    std::vector<ImportedPage2DNurbsControlPoint> controlPoints;
    std::vector<double> knots;
    uint8_t degree = 3;
    bool isClosed = false;
    ImportedPage2DStyle style;
};

struct ImportedPage2DDimension {
    double p1X = 0, p1Y = 0;
    double p2X = 0, p2Y = 0;
    double dimLineX = 0, dimLineY = 0;
    float textHeightCU = 3.5f;
    float arrowSizeCU = 2.5f;
    uint8_t kind = 2; // Cad2DDimensionKind: 0=LinearHorizontal, 1=LinearVertical, 2=Aligned, 3=Radius
    std::string textOverrideUtf8;
    ImportedPage2DStyle style;
};

// A 2D asset (DXF "block") definition and its hidden master geometry, in the block's own frame.
struct ImportedAsset2DDefinition {
    uint32_t key = 0;      // Worker-local id referenced by ImportedAsset2DInsert::key.
    double baseX = 0, baseY = 0;
    std::vector<ImportedPage2DLine> lines;
    std::vector<ImportedPage2DText> texts;
    std::vector<ImportedPage2DPolygon> polygons;
    std::vector<ImportedPage2DPolyline> polylines;
    std::vector<ImportedPage2DCircle> circles;
    std::vector<ImportedPage2DArc> arcs;
    std::vector<ImportedPage2DEllipse> ellipses;
    std::vector<ImportedPage2DPointEntity> points;
    std::vector<ImportedPage2DLeader> leaders;
    std::vector<ImportedPage2DHatch> hatches;
    std::vector<ImportedPage2DNurbs> nurbs;
    std::vector<ImportedPage2DDimension> dimensions;
};

struct ImportedAsset2DInsert {
    uint32_t key = 0;      // References an ImportedAsset2DDefinition::key.
    double x = 0, y = 0;
    // Per-instance transform baked into the members at materialization; negative scale = mirror.
    double scaleX = 1.0, scaleY = 1.0;
    double rotationDegrees = 0.0; // Counter-clockwise.
};

struct ImportedPage2DContent {
    std::wstring sourceFile;
    double recenterX = 0.0;
    double recenterY = 0.0;
    std::vector<ImportedPage2DLayer> layers;
    std::vector<ImportedPage2DLine> lines;
    std::vector<ImportedPage2DText> texts;
    std::vector<ImportedPage2DPolygon> polygons;
    std::vector<ImportedPage2DPolyline> polylines;
    std::vector<ImportedPage2DCircle> circles;
    std::vector<ImportedPage2DArc> arcs;
    std::vector<ImportedPage2DEllipse> ellipses;
    std::vector<ImportedPage2DPointEntity> points;
    std::vector<ImportedPage2DLeader> leaders;
    std::vector<ImportedPage2DHatch> hatches;
    std::vector<ImportedPage2DNurbs> nurbs;
    std::vector<ImportedPage2DDimension> dimensions;
    std::vector<ImportedAsset2DDefinition> assetDefinitions;
    std::vector<ImportedAsset2DInsert> assetInserts;
};

// Main thread (UI dispatch): file-open dialogs for .std and .dxf files. Empty string if cancelled.
std::wstring PromptForStdFilePath();
std::wstring PromptForDxfFilePath();

// Main thread (UI dispatch): shows the .std open dialog and queues an
// ACTION_TYPE::IMPORT_STD_FILE action on the tab. Returns false when the
// user cancelled or no tab is active.
bool QueueImportStdCommand(DATASETTAB* tab);

// Queues an import of a known file path (no dialog). Used by the UI command
// above and by the VISHWAKARMA_AUTO_IMPORT_STD dev/testing hook.
bool QueueImportStdFile(DATASETTAB* tab, const std::wstring& stdFilePath);

// Same pair for the DXF importer. The command variant refuses (with a message
// box) when no Page2D internal sub-tab is currently open, per import policy.
bool QueueImportDxfCommand(DATASETTAB* tab);
bool QueueImportDxfFile(DATASETTAB* tab, const std::wstring& dxfFilePath);

// Releases a queued import path payload without running the worker (used when
// the engineering thread aborts an import, e.g. no Page2D open anymore).
void ReleaseQueuedImportPath(uint64_t payloadId);

// Engineering thread: runs the out-of-process import worker for a queued
// request. payloadId is the ACTION_DETAILS::objectId of that action (owns
// the path payload; always released here). Returns nullptr and fills error
// on failure. Caller owns the returned model (delete when done).
ImportedStructuralModel* RunQueuedStdImport(uint64_t payloadId, std::string& error);

// Engineering thread: DXF variant; returns validated Page2D content.
ImportedPage2DContent* RunQueuedDxfImport(uint64_t payloadId, std::string& error);

} // namespace ExtensionCommunications
