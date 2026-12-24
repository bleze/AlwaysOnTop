#include "AlwaysOnTop/GlyphBitmap.h"

#include <iterator>

HBITMAP CreateGlyphBitmap(wchar_t glyph, int size, int height, COLORREF color)
{
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = size;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bitmap == nullptr) {
        return nullptr;
    }

    HDC dc = CreateCompatibleDC(nullptr);
    HGDIOBJ oldBitmap = SelectObject(dc, bitmap);

    const auto createFont = [size](const wchar_t* face) {
        return CreateFontW(
            -size, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
    };
    constexpr wchar_t kFluentFont[] = L"Segoe Fluent Icons";
    HFONT font = createFont(kFluentFont);
    HGDIOBJ oldFont = SelectObject(dc, font);
    wchar_t actualFace[LF_FACESIZE] = {};
    GetTextFaceW(dc, static_cast<int>(std::size(actualFace)), actualFace);
    if (_wcsicmp(actualFace, kFluentFont) != 0) {
        SelectObject(dc, oldFont);
        DeleteObject(font);
        constexpr wchar_t kMdl2Font[] = L"Segoe MDL2 Assets";
        font = createFont(kMdl2Font);
        SelectObject(dc, font);
        GetTextFaceW(dc, static_cast<int>(std::size(actualFace)), actualFace);
        if (_wcsicmp(actualFace, kMdl2Font) != 0) {
            SelectObject(dc, oldFont);
            SelectObject(dc, oldBitmap);
            DeleteObject(font);
            DeleteDC(dc);
            DeleteObject(bitmap);
            return nullptr;
        }
    }

    // White on black, so each pixel's brightness is the glyph's coverage.
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    RECT rect = {0, 0, size, height};
    DrawTextW(dc, &glyph, 1, &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    GdiFlush();

    auto* pixels = static_cast<DWORD*>(bits);
    for (int i = 0; i < size * height; ++i) {
        const DWORD alpha = pixels[i] & 0xFF;
        const DWORD red = GetRValue(color) * alpha / 255;
        const DWORD green = GetGValue(color) * alpha / 255;
        const DWORD blue = GetBValue(color) * alpha / 255;
        pixels[i] = (alpha << 24) | (red << 16) | (green << 8) | blue;
    }

    SelectObject(dc, oldFont);
    SelectObject(dc, oldBitmap);
    DeleteObject(font);
    DeleteDC(dc);
    return bitmap;
}
