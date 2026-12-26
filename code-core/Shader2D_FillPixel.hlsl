// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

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

float4 DecodeABGR(uint colorABGR) {
    float r = ((colorABGR >> 0) & 0xFF) / 255.0;
    float g = ((colorABGR >> 8) & 0xFF) / 255.0;
    float b = ((colorABGR >> 16) & 0xFF) / 255.0;
    float a = ((colorABGR >> 24) & 0xFF) / 255.0;
    return float4(r, g, b, a);
}

// Signed distance in pixels to a repeating family of horizontal lines spaced `spacingPat` apart.
float HatchLineCoverage(float coordPat, float spacingPat, float halfWidthPx, float pxPerPat) {
    float periodPx = spacingPat * pxPerPat;
    if (periodPx < 2.5) {
        return saturate((halfWidthPx * 2.0) / max(periodPx, 0.001));
    }
    float m = coordPat - floor(coordPat / spacingPat + 0.5) * spacingPat;
    float distPx = abs(m) * pxPerPat;
    float cov = saturate(halfWidthPx + 0.5 - distPx);
    float fade = saturate((periodPx - 2.5) / 2.5);
    float avg = saturate((halfWidthPx * 2.0) / max(periodPx, 0.001));
    return lerp(avg, cov, fade);
}

float2 Rotate2D(float2 v, float angleRad) {
    float c = cos(angleRad);
    float s = sin(angleRad);
    return float2(v.x * c - v.y * s, v.x * s + v.y * c);
}

float4 main(PSInput input) : SV_TARGET {
    float4 color = DecodeABGR(input.colorABGR);
    if (input.pattern == 0u) { // Solid
        return color;
    }

    float2 rel = Rotate2D(input.worldPosCU - input.originCU, -input.patternAngleRad) / input.patternScale;
    float pxPerPat = input.zoomPxPerCU * input.patternScale;
    float hw = max(input.lineWeightPx * 0.5, 0.5);
    const float kInvSqrt2 = 0.70710678118;
    const float kBaseSpacing = 5.0;
    float cov = 0.0;

    if (input.pattern == 1u) { // Ansi31: 45 deg single
        float u = (rel.x - rel.y) * kInvSqrt2;
        cov = HatchLineCoverage(u, kBaseSpacing, hw, pxPerPat);
    } else if (input.pattern == 2u) { // Ansi32: 45 deg double steel pair
        float u = (rel.x - rel.y) * kInvSqrt2;
        float c0 = HatchLineCoverage(u, kBaseSpacing * 2.0, hw, pxPerPat);
        float c1 = HatchLineCoverage(u - kBaseSpacing * 0.45, kBaseSpacing * 2.0, hw, pxPerPat);
        cov = max(c0, c1);
    } else if (input.pattern == 3u) { // Cross: 0 / 90 deg
        cov = max(HatchLineCoverage(rel.x, kBaseSpacing, hw, pxPerPat),
                  HatchLineCoverage(rel.y, kBaseSpacing, hw, pxPerPat));
    } else if (input.pattern == 4u) { // DiagCross: 45 / 135 deg
        float u = (rel.x - rel.y) * kInvSqrt2;
        float v = (rel.x + rel.y) * kInvSqrt2;
        cov = max(HatchLineCoverage(u, kBaseSpacing, hw, pxPerPat),
                  HatchLineCoverage(v, kBaseSpacing, hw, pxPerPat));
    } else if (input.pattern == 5u) { // Horizontal: 0 deg
        cov = HatchLineCoverage(rel.y, kBaseSpacing, hw, pxPerPat);
    } else if (input.pattern == 6u) { // Vertical: 90 deg
        cov = HatchLineCoverage(rel.x, kBaseSpacing, hw, pxPerPat);
    } else if (input.pattern == 7u) { // Dots: staggered dot grid
        float sp = kBaseSpacing;
        float periodPx = sp * pxPerPat;
        if (periodPx < 3.0) {
            cov = 0.18;
        } else {
            float row = floor(rel.y / sp + 0.5);
            float oddShift = (fmod(abs(row), 2.0) > 0.5) ? (sp * 0.5) : 0.0;
            float dx = (rel.x - oddShift) - floor((rel.x - oddShift) / sp + 0.5) * sp;
            float dy = rel.y - row * sp;
            float distPx = length(float2(dx, dy)) * pxPerPat;
            float dotR = max(hw * 1.4, 0.9);
            float rawCov = saturate(dotR + 0.5 - distPx);
            float fade = saturate((periodPx - 3.0) / 3.0);
            cov = lerp(0.18, rawCov, fade);
        }
    } else {
        cov = 1.0;
    }

    if (cov <= 0.001) discard;
    return float4(color.rgb, color.a * cov);
}
