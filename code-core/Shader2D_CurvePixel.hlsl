// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

struct PSInput {
    float4 position : SV_POSITION;
    float2 screenPositionPx : TEXCOORD0;
    nointerpolation float2 centerPx : TEXCOORD1;
    nointerpolation float2 radiiPx : TEXCOORD2;
    nointerpolation float2 angleRange : TEXCOORD3;
    nointerpolation float2 startPx : TEXCOORD4;
    nointerpolation float2 endPx : TEXCOORD5;
    nointerpolation float halfWidthPx : TEXCOORD6;
    nointerpolation uint colorABGR : COLOR0;
    nointerpolation uint curveType : TEXCOORD7;
    nointerpolation float rotationRadians : TEXCOORD8;
    nointerpolation uint lineType : TEXCOORD9;
    nointerpolation float2 radiiCU : TEXCOORD10;
    nointerpolation float zoomPxPerCU : TEXCOORD11;
};

float4 DecodeABGR(uint colorABGR) {
    float r = ((colorABGR >> 0) & 0xFF) / 255.0;
    float g = ((colorABGR >> 8) & 0xFF) / 255.0;
    float b = ((colorABGR >> 16) & 0xFF) / 255.0;
    float a = ((colorABGR >> 24) & 0xFF) / 255.0;
    return float4(r, g, b, a);
}

float NormalizeAngle(float angle) {
    static const float Tau = 6.28318530718;
    return fmod(fmod(angle, Tau) + Tau, Tau);
}

bool AngleInCCWSweep(float angle, float startAngle, float endAngle) {
    static const float Tau = 6.28318530718;
    angle = NormalizeAngle(angle);
    startAngle = NormalizeAngle(startAngle);
    endAngle = NormalizeAngle(endAngle);
    if (endAngle < startAngle) endAngle += Tau;
    if (angle < startAngle) angle += Tau;
    return angle <= endAngle;
}

float DashSpanSignedDist(float phase, float start, float len) {
    return max(start - phase, phase - (start + len));
}

float EvaluateLineTypeCoverage(float distCU, uint lineType, float zoomPxPerCU) {
    if (lineType == 0u) return 1.0;

    float period = 9.0;
    float sdistCU = -1.0;
    if (lineType == 1u) { // Dashed
        period = 9.0;
        float p = fmod(max(distCU, 0.0), period);
        sdistCU = DashSpanSignedDist(p, 0.0, 6.0);
    } else if (lineType == 2u) { // Center
        period = 18.0;
        float p = fmod(max(distCU, 0.0), period);
        sdistCU = min(DashSpanSignedDist(p, 0.0, 12.0), DashSpanSignedDist(p, 14.0, 2.0));
    } else if (lineType == 3u) { // Hidden
        period = 4.5;
        float p = fmod(max(distCU, 0.0), period);
        sdistCU = DashSpanSignedDist(p, 0.0, 3.0);
    } else if (lineType == 4u) { // DashDot
        period = 12.8;
        float p = fmod(max(distCU, 0.0), period);
        sdistCU = min(DashSpanSignedDist(p, 0.0, 8.0), DashSpanSignedDist(p, 10.0, 0.8));
    } else if (lineType == 5u) { // Dotted
        period = 3.0;
        float p = fmod(max(distCU, 0.0), period);
        sdistCU = DashSpanSignedDist(p, 0.0, 0.8);
    } else if (lineType == 6u) { // Phantom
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

float EllipseStrokeDistance(float2 screenPx, float2 centerPx, float2 radiiPx,
    float rotationRadians, out float curveAngle) {
    float2 safeRadii = max(radiiPx, float2(0.0001, 0.0001));
    float2 localPx = screenPx - centerPx;
    float2 localModel = float2(localPx.x, -localPx.y); // Screen y grows downward; model y up.
    float c = cos(rotationRadians);
    float s = sin(rotationRadians);
    // Un-rotate into the curve's local frame before normalizing by the radii.
    float2 unrotated = float2(localModel.x * c + localModel.y * s,
                              -localModel.x * s + localModel.y * c);
    float2 normalizedModel = unrotated / safeRadii;

    if (dot(normalizedModel, normalizedModel) <= 0.00000001) {
        curveAngle = 0.0;
    }
    else {
        curveAngle = atan2(normalizedModel.y, normalizedModel.x);
    }

    float2 localClosest = float2(cos(curveAngle) * safeRadii.x, sin(curveAngle) * safeRadii.y);
    float2 rotatedClosest = float2(localClosest.x * c - localClosest.y * s,
                                   localClosest.x * s + localClosest.y * c);
    float2 closestPx = centerPx + float2(rotatedClosest.x, -rotatedClosest.y);
    return length(screenPx - closestPx);
}

float4 main(PSInput input) : SV_TARGET {
    float curveAngle = 0.0;
    float distanceToStroke = EllipseStrokeDistance(input.screenPositionPx, input.centerPx,
        input.radiiPx, input.rotationRadians, curveAngle);

    if (input.curveType == 2u) {
        const bool inSweep = AngleInCCWSweep(curveAngle, input.angleRange.x, input.angleRange.y);
        const float capDistance = min(length(input.screenPositionPx - input.startPx),
            length(input.screenPositionPx - input.endPx));
        distanceToStroke = inSweep ? min(distanceToStroke, capDistance) : capDistance;
    }

    float aa = max(fwidth(distanceToStroke), 0.0001);
    float coverage = saturate((input.halfWidthPx + aa * 0.5 - distanceToStroke) / aa);
    if (input.lineType != 0u) {
        float baseAngle = (input.curveType == 2u) ? NormalizeAngle(input.angleRange.x) : 0.0;
        float deltaAngle = NormalizeAngle(NormalizeAngle(curveAngle) - baseAngle);
        float avgRadiusCU = 0.5 * (input.radiiCU.x + input.radiiCU.y);
        coverage *= EvaluateLineTypeCoverage(deltaAngle * avgRadiusCU, input.lineType, input.zoomPxPerCU);
    }
    float4 color = DecodeABGR(input.colorABGR);
    return float4(color.rgb, color.a * coverage);
}
