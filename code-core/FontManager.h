// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
#include <iostream>
// Global / static
#include "ft2build.h"
#include FT_FREETYPE_H
extern FT_Library ft;
extern FT_Face    ftFace;
extern bool       fontInitialized;

bool InitFontSystem();
