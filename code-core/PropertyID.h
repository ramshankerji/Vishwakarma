// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// Global semantic PropertyID registry (Option P2 — website/content/software/propertiesPane.md).
//
// Zero per-instance RAM cost: PropertyID is NEVER stored on META_DATA or derived object instances.
// It lives strictly in static read-only descriptor tables (.rdata, once per class).
//
// Immutability rule: once a PropertyID is assigned, NEVER renumber or reuse it; only append new
// IDs within the appropriate band. RAM-only / derived display properties use PropertyID::None (0).

#include <cstdint>

enum class PropertyID : uint32_t {
    // 0: Transient / RAM-only / derived display rows (never persisted or synced).
    None = 0,

    // 1 - 999: Common / Identity / Visual / Styling (shared across 2D, 3D, Logical).
    Name           = 1,
    ShortCode      = 2,
    Layer          = 3,
    Color          = 4,
    LineWeight     = 5,
    LineWeightMode = 6,
    LineType       = 7,
    DrawOrder      = 8,
    Opacity        = 9,
    ColorSource          = 10,
    LineTypeSource       = 11,
    PrintThicknessSource = 12,
    IsVisible            = 13,
    IsLocked             = 14,
    LayerIndex           = 15,

    // 1000 - 1999: Core Geometry (shared across 2D and 3D).
    CenterX       = 1001,
    CenterY       = 1002,
    CenterZ       = 1003,
    Point1X       = 1010,
    Point1Y       = 1011,
    Point1Z       = 1012,
    Point2X       = 1013,
    Point2Y       = 1014,
    Point2Z       = 1015,
    StartX        = 1020,
    StartY        = 1021,
    EndX          = 1022,
    EndY          = 1023,
    ApexX         = 1030,
    ApexY         = 1031,
    ApexZ         = 1032,
    BaseCenterX   = 1033,
    BaseCenterY   = 1034,
    BaseCenterZ   = 1035,
    BottomCenterX = 1036,
    BottomCenterY = 1037,
    BottomCenterZ = 1038,
    TopCenterX    = 1039,
    TopCenterY    = 1040,
    TopCenterZ    = 1041,
    Radius        = 1050,
    RadiusX       = 1051,
    RadiusY       = 1052,
    RadiusZ       = 1053,
    MajorRadius   = 1054,
    MinorRadius   = 1055,
    BottomRadius  = 1056,
    TopRadius     = 1057,
    SizeX         = 1060,
    SizeY         = 1061,
    SizeZ         = 1062,
    RotationX     = 1070,
    RotationY     = 1071,
    RotationZ     = 1072,
    SegmentCount  = 1080,
    WidthMM       = 1090,
    HeightMM      = 1091,
    IsClosed         = 1092,
    ControlPointType = 1093,

    // 2000 - 2999: 2D Annotation & Assets.
    TextContent       = 2001,
    TextHeight        = 2002,
    TextJustification = 2003,
    TextFont          = 2004,
    TextOffsetX       = 2005,
    TextOffsetY       = 2006,
    AssetDefinitionId = 2020,
    AssetScaleX       = 2021,
    AssetScaleY       = 2022,
    DimensionKind         = 2030,
    ArrowSize             = 2031,
    DimensionTextOverride = 2032,

    // Hatch2D (2040 - 2044)
    HatchPattern = 2040,
    HatchScale   = 2041,
    HatchAngle   = 2042,
    HatchOriginX = 2043,
    HatchOriginY = 2044,

    // Nurbs2D (2045)
    NurbsDegree  = 2045,

    // Grid2D (2050 - 2056)
    GridXSpacings    = 2050,
    GridYSpacings    = 2051,
    GridXLabels      = 2052,
    GridYLabels      = 2053,
    GridBubbleRadius = 2054,
    GridExtension    = 2055,
    GridBubbleSides  = 2056,

    // RevCloud2D (2060 - 2062)
    RevCloudArcLength   = 2060,
    RevCloudBulgeRatio  = 2061,
    RevCloudInvertBulge = 2062,

    // Paragraph2D (2065 - 2068)
    ParagraphBoxWidth      = 2065,
    ParagraphLineSpacing   = 2066,
    ParagraphShowBorder    = 2067,
    ParagraphBorderPadding = 2068,

    // Table2D (2070 - 2077)
    TableRows             = 2070,
    TableCols             = 2071,
    TableDefaultColWidth  = 2072,
    TableDefaultRowHeight = 2073,
    TableHeaderRows       = 2074,
    TableActiveRow        = 2075,
    TableActiveCol        = 2076,
    TableCellText         = 2077,

    // Array2D (2080 - 2090)
    ArrayKind             = 2080,
    ArrayRows             = 2081,
    ArrayCols             = 2082,
    ArraySpacingX         = 2083,
    ArraySpacingY         = 2084,
    ArrayAngle            = 2085,
    ArrayPolarCount       = 2086,
    ArrayPolarTotalAngle  = 2087,
    ArrayPolarStepAngle   = 2088,
    ArrayPolarUseStep     = 2089,
    ArrayPolarRotateItems = 2090,

    // 3000 - 3999: 3D Surface / Face Colors.
    ColorBase    = 3001,
    ColorTop     = 3002,
    ColorIncline = 3003,
    ColorOuter   = 3004,
    ColorInner   = 3005,
    ColorCap     = 3006,
    ColorFace    = 3007,
    ColorRim     = 3008,
    ColorBore    = 3009,
    ColorMain    = 3010,

    // 4000 - 4999: Piping & Fittings.
    OutsideDiameter       = 4001,
    InsideDiameter        = 4002,
    BendRadius            = 4003,
    SweepAngle            = 4004,
    MainOutsideDiameter   = 4010,
    MainInsideDiameter    = 4011,
    BranchAngle           = 4012,
    BranchLength          = 4013,
    BranchOutsideDiameter = 4014,
    BranchInsideDiameter  = 4015,
    FlangeOuterDiameter   = 4020,
    BoreDiameter          = 4021,
    RaisedFaceDiameter    = 4022,
    RaisedFaceProjection  = 4023,

    // 5000 - 5999: Structural.
    ProfileId         = 5001,
    SectionParameter1 = 5002,
    SectionParameter2 = 5003,

    // 6000 - 999,999: Reserved Discipline Bands (1,000 IDs per discipline).
    // 1,000,000+: Future Custom / User / Extension Properties.
};
