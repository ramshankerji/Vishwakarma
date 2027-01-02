// Copyright (c) 2025-2027 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
struct PixelShaderInput
{
    float4 Color : COLOR;
};

float4 main(PixelShaderInput IN) : SV_Target
{
    return IN.Color;
}
