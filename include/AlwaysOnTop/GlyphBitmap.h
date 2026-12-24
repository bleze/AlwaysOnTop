#pragma once

#include <windows.h>

// Renders one icon-font glyph as the premultiplied 32-bit bitmap themed menus
// expect. The bitmap is as wide as the glyph, which is centered in its height. The caller deletes it. Null if Windows has neither icon font.
[[nodiscard]] HBITMAP CreateGlyphBitmap(wchar_t glyph, int size, int height, COLORREF color);
