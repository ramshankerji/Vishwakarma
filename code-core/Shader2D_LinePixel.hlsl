// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

struct PSInput {
    float4 position : SV_POSITION;
    float2 screenPositionPx : TEXCOORD0;
    nointerpolation float2 p0Px : TEXCOORD1;
    nointerpolation float2 p1Px : TEXCOORD2;
    nointerpolation float halfWidthPx : TEXCOORD3;
    nointerpolation uint colorABGR : COLOR0;
    nointerpolation float segLenCU : TEXCOORD4;
    nointerpolation uint lineType : TEXCOORD5;
    nointerpolation float zoomPxPerCU : TEXCOORD6;
    nointerpolation float dashPhaseCU : TEXCOORD7;
};

float4 DecodeABGR(uint colorABGR) {
    float r = ((colorABGR >> 0) & 0xFF) / 255.0;
    float g = ((colorABGR >> 8) & 0xFF) / 255.0;
    float b = ((colorABGR >> 16) & 0xFF) / 255.0;
    float a = ((colorABGR >> 24) & 0xFF) / 255.0;
    return float4(r, g, b, a);
}

// Signed distance (CU) to the nearest dash boundary inside one cycle: <= 0 means drawn (on).
float DashSpanSignedDist(float phase, float start, float len) {
    return max(start - phase, phase - (start + len));
}

// Evaluates system linetype coverage in Computer Units with 1px AA and zoom-out fade-to-solid.
float EvaluateLineTypeCoverage(float distCU, uint lineType, float zoomPxPerCU) {
    if (lineType == 0u) return 1.0;

    float period = 9.0;
    float sdistCU = -1.0;
    if (lineType == 1u) { // Dashed: 6 on, 3 off
        period = 9.0;
        float p = fmod(max(distCU, 0.0), period);
        sdistCU = DashSpanSignedDist(p, 0.0, 6.0);
    } else if (lineType == 2u) { // Center: 12 on, 2 off, 2 on, 2 off
        period = 18.0;
        float p = fmod(max(distCU, 0.0), period);
        sdistCU = min(DashSpanSignedDist(p, 0.0, 12.0), DashSpanSignedDist(p, 14.0, 2.0));
    } else if (lineType == 3u) { // Hidden: 3 on, 1.5 off
        period = 4.5;
        float p = fmod(max(distCU, 0.0), period);
        sdistCU = DashSpanSignedDist(p, 0.0, 3.0);
    } else if (lineType == 4u) { // DashDot: 8 on, 2 off, 0.8 on, 2 off
        period = 12.8;
        float p = fmod(max(distCU, 0.0), period);
        sdistCU = min(DashSpanSignedDist(p, 0.0, 8.0), DashSpanSignedDist(p, 10.0, 0.8));
    } else if (lineType == 5u) { // Dotted: 0.8 on, 2.2 off
        period = 3.0;
        float p = fmod(max(distCU, 0.0), period);
        sdistCU = DashSpanSignedDist(p, 0.0, 0.8);
    } else if (lineType == 6u) { // Phantom: 12 on, 2 off, 2 on, 2 off, 2 on, 2 off
        period = 22.0;
        float p = fmod(max(distCU, 0.0), period);
        sdistCU = min(DashSpanSignedDist(p, 0.0, 12.0),
            min(DashSpanSignedDist(p, 14.0, 2.0), DashSpanSignedDist(p, 18.0, 2.0)));
    } else {
        return 1.0;
    }

    float periodPx = period * zoomPxPerCU;
    if (periodPx < 2.5) return 1.0;

    float dashCov = saturate(0.5 - sdistCU * zoomPxPerCU);
    float fade = saturate((periodPx - 2.5) / 2.5);
    return lerp(1.0, dashCov, fade);
}

float4 main(PSInput input) : SV_TARGET {
    float2 ba = input.p1Px - input.p0Px;
    float segmentLengthSquared = max(dot(ba, ba), 0.0001);
    float t = saturate(dot(input.screenPositionPx - input.p0Px, ba) / segmentLengthSquared);
    float2 closest = input.p0Px + ba * t;
    float distanceToSegment = length(input.screenPositionPx - closest);

    float aa = max(fwidth(distanceToSegment), 0.0001);
    float coverage = saturate((input.halfWidthPx + aa * 0.5 - distanceToSegment) / aa);
    if (input.lineType != 0u) {
        coverage *= EvaluateLineTypeCoverage(input.dashPhaseCU + t * input.segLenCU, input.lineType, input.zoomPxPerCU);
    }
    float4 color = DecodeABGR(input.colorABGR);
    return float4(color.rgb, color.a * coverage);
}
