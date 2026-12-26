// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

cbuffer Cad2DViewConstants : register(b0) {
    float2 viewCenterCU;
    float zoomPixelsPerCU;
    float dpiY;
    float2 viewportSizePx;
    float minLineWeightPx;
    float padding0;
};

struct Cad2DFillRecord {
    float2 p0CU;
    float2 p1CU;
    float2 p2CU;
    float2 originCU;
    float patternScale;
    float patternAngleRad;
    float lineWeight;
    uint patternAndMode; // low 16b: Cad2DHatchPattern; bits 16..23: printThicknessMode
    uint colorABGR;
    uint flags;          // bit 0: selected, bit 1: hidden
    uint bgColorABGR;
    uint pad1;
};

StructuredBuffer<Cad2DFillRecord> Fills : register(t0);

struct PSInput {
    float4 position : SV_POSITION;
    float2 worldPosCU : TEXCOORD0;
    nointerpolation float2 originCU : TEXCOORD1;
    nointerpolation float patternScale : TEXCOORD2;
    nointerpolation float patternAngleRad : TEXCOORD3;
    nointerpolation float lineWeightPx : TEXCOORD4;
    nointerpolation uint pattern : TEXCOORD5;
    nointerpolation uint colorABGR : COLOR0;
    nointerpolation float zoomPxPerCU : TEXCOORD6;
};

float2 ModelToScreen(float2 pCU) {
    float2 delta = pCU - viewCenterCU;
    return float2(
        viewportSizePx.x * 0.5 + delta.x * zoomPixelsPerCU,
        viewportSizePx.y * 0.5 - delta.y * zoomPixelsPerCU);
}

float4 ScreenToClip(float2 screenPx) {
    float2 safeViewport = max(viewportSizePx, float2(1.0, 1.0));
    return float4(
        screenPx.x / safeViewport.x * 2.0 - 1.0,
        1.0 - screenPx.y / safeViewport.y * 2.0,
        0.0,
        1.0);
}

float ResolveLineWidthPx(float lineWeight, uint weightMode) {
    float widthPx = lineWeight;
    if (weightMode == 0u) {
        widthPx = lineWeight * zoomPixelsPerCU;
    } else if (weightMode == 2u) {
        widthPx = lineWeight * dpiY / 25.4;
    }
    return max(widthPx, minLineWeightPx);
}

PSInput main(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID) {
    Cad2DFillRecord rec = Fills[instanceId];

    if (rec.flags & 2u) {
        PSInput hidden = (PSInput)0;
        hidden.position = float4(0.0, 0.0, 0.0, 1.0);
        return hidden;
    }

    float2 pCU = (vertexId == 0u) ? rec.p0CU : ((vertexId == 1u) ? rec.p1CU : rec.p2CU);
    uint pattern = rec.patternAndMode & 0xFFFFu;
    uint weightMode = (rec.patternAndMode >> 16) & 0xFFu;

    uint colorABGR = rec.colorABGR;
    if (rec.flags & 1u) {
        // Deep blue selection highlight (ABGR 0xFFA6260D); cap solid fill alpha so interior strokes stay visible.
        if (pattern == 0u) {
            uint origA = (colorABGR >> 24) & 0xFFu;
            uint selA = min(origA, 115u);
            colorABGR = (selA << 24) | 0x00A6260Du;
        } else {
            colorABGR = 0xFFA6260Du;
        }
    }

    PSInput output;
    output.worldPosCU = pCU;
    output.position = ScreenToClip(ModelToScreen(pCU));
    output.originCU = rec.originCU;
    output.patternScale = max(rec.patternScale, 0.001);
    output.patternAngleRad = rec.patternAngleRad;
    output.lineWeightPx = ResolveLineWidthPx(rec.lineWeight, weightMode);
    output.pattern = pattern;
    output.colorABGR = colorABGR;
    output.zoomPxPerCU = zoomPixelsPerCU;
    return output;
}
