#define NOMINMAX

#include "DrawnWindow.h"

#include "Theme.h"
#include "resource.h"

#include <dwmapi.h>
#include <oleacc.h>
#include <shellscalingapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace {

using Microsoft::WRL::ComPtr;

[[nodiscard]] D2D1_COLOR_F SystemColor(int index)
{
    const COLORREF color = GetSysColor(index);
    return D2D1::ColorF(GetRValue(color) / 255.0f, GetGValue(color) / 255.0f, GetBValue(color) / 255.0f);
}

// The user's accent color in the shade Windows itself uses for buttons.
[[nodiscard]] D2D1_COLOR_F AccentColor(bool dark)
{
    BYTE palette[32] = {};
    DWORD size = sizeof(palette);
    if (RegGetValueW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent",
            L"AccentPalette",
            RRF_RT_REG_BINARY,
            nullptr,
            palette,
            &size) == ERROR_SUCCESS &&
        size == sizeof(palette)) {
        // Eight RGBA colors, lightest first, with the accent itself at 3.
        const BYTE* color = palette + (dark ? 1 : 4) * 4;
        return D2D1::ColorF(color[0] / 255.0f, color[1] / 255.0f, color[2] / 255.0f);
    }
    return dark ? D2D1::ColorF(0x60CDFF) : D2D1::ColorF(0x005FB8);
}

[[nodiscard]] Palette MakePalette()
{
    if (IsHighContrastEnabled()) {
        const D2D1_COLOR_F window = SystemColor(COLOR_WINDOW);
        const D2D1_COLOR_F text = SystemColor(COLOR_WINDOWTEXT);
        const D2D1_COLOR_F face = SystemColor(COLOR_BTNFACE);
        return {window, window, window, text, window, text, text, face, face, face,
                SystemColor(COLOR_BTNTEXT), SystemColor(COLOR_HIGHLIGHT), SystemColor(COLOR_HIGHLIGHTTEXT),
                SystemColor(COLOR_GRAYTEXT)};
    }
    if (IsSystemDarkModeEnabled()) {
        return {Gray(0.125f), Gray(1, 0.055f), Gray(0.22f), Gray(1, 0.08f), Gray(0, 0.18f), Gray(1),
                Gray(1, 0.786f), Gray(1, 0.07f), Gray(1, 0.11f), Gray(1, 0.035f), Gray(1, 0.1f),
                AccentColor(true), Gray(0), Gray(1, 0.36f)};
    }
    return {Gray(0.953f), Gray(1, 0.7f), Gray(1), Gray(0, 0.08f), Gray(0, 0.03f), Gray(0, 0.896f),
            Gray(0, 0.62f), Gray(1, 0.8f), Gray(0.965f, 0.8f), Gray(0.94f, 0.6f), Gray(0, 0.16f),
            AccentColor(false), Gray(1), Gray(0, 0.36f)};
}

// Exposes the drawn controls to screen readers. Child ids are 1-based indexes
// into the window's controls.
class DrawnWindowAccessible final : public IAccessible {
public:
    explicit DrawnWindowAccessible(std::shared_ptr<DrawnWindow*> window) : window_(std::move(window)) {}

    IFACEMETHODIMP QueryInterface(REFIID iid, void** object) override
    {
        if (iid == IID_IUnknown || iid == IID_IDispatch || iid == IID_IAccessible) {
            *object = static_cast<IAccessible*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&references_); }
    IFACEMETHODIMP_(ULONG) Release() override
    {
        const ULONG count = InterlockedDecrement(&references_);
        if (count == 0) {
            delete this;
        }
        return count;
    }

    IFACEMETHODIMP GetTypeInfoCount(UINT* count) override
    {
        *count = 0;
        return S_OK;
    }
    IFACEMETHODIMP GetTypeInfo(UINT, LCID, ITypeInfo**) override { return E_NOTIMPL; }
    IFACEMETHODIMP GetIDsOfNames(REFIID, LPOLESTR*, UINT, LCID, DISPID*) override { return E_NOTIMPL; }
    IFACEMETHODIMP Invoke(DISPID, REFIID, LCID, WORD, DISPPARAMS*, VARIANT*, EXCEPINFO*, UINT*) override
    {
        return E_NOTIMPL;
    }

    IFACEMETHODIMP get_accParent(IDispatch** parent) override
    {
        *parent = nullptr;
        if (Window() == nullptr) {
            return RPC_E_DISCONNECTED;
        }
        return AccessibleObjectFromWindow(
            Window()->Handle(), static_cast<DWORD>(OBJID_WINDOW), IID_IDispatch, reinterpret_cast<void**>(parent));
    }
    IFACEMETHODIMP get_accChildCount(long* count) override
    {
        *count = Window() != nullptr ? static_cast<long>(Window()->ControlCount()) : 0;
        return S_OK;
    }
    IFACEMETHODIMP get_accChild(VARIANT, IDispatch** child) override
    {
        *child = nullptr;
        return S_FALSE; // The children are simple elements, reached through us.
    }
    IFACEMETHODIMP get_accName(VARIANT child, BSTR* name) override
    {
        *name = nullptr;
        if (IsSelf(child)) {
            if (Window() == nullptr) {
                return RPC_E_DISCONNECTED;
            }
            wchar_t title[64] = {};
            GetWindowTextW(Window()->Handle(), title, static_cast<int>(std::size(title)));
            *name = SysAllocString(title);
            return S_OK;
        }
        const int index = Find(child);
        if (index < 0) {
            return E_INVALIDARG;
        }
        *name = SysAllocString(Window()->ControlName(index).c_str());
        return S_OK;
    }
    IFACEMETHODIMP get_accValue(VARIANT, BSTR* value) override { return Empty(value); }
    IFACEMETHODIMP get_accDescription(VARIANT, BSTR* description) override { return Empty(description); }
    IFACEMETHODIMP get_accRole(VARIANT child, VARIANT* role) override
    {
        role->vt = VT_I4;
        role->lVal = IsSelf(child) ? ROLE_SYSTEM_CLIENT : ROLE_SYSTEM_PUSHBUTTON;
        return S_OK;
    }
    IFACEMETHODIMP get_accState(VARIANT child, VARIANT* state) override
    {
        state->vt = VT_I4;
        state->lVal = STATE_SYSTEM_FOCUSABLE;
        const int index = Find(child);
        if (index < 0) {
            return IsSelf(child) ? S_OK : E_INVALIDARG;
        }
        if (!Window()->IsControlEnabled(index)) {
            state->lVal = STATE_SYSTEM_UNAVAILABLE;
        } else if (child.lVal == Window()->FocusIndex() + 1 && GetFocus() == Window()->Handle()) {
            state->lVal |= STATE_SYSTEM_FOCUSED;
        }
        if (!Window()->IsControlOnScreen(index)) {
            state->lVal |= STATE_SYSTEM_OFFSCREEN;
        }
        return S_OK;
    }
    IFACEMETHODIMP get_accHelp(VARIANT, BSTR* help) override { return Empty(help); }
    IFACEMETHODIMP get_accHelpTopic(BSTR* file, VARIANT, long*) override { return Empty(file); }
    IFACEMETHODIMP get_accKeyboardShortcut(VARIANT, BSTR* shortcut) override { return Empty(shortcut); }
    IFACEMETHODIMP get_accFocus(VARIANT* child) override
    {
        child->vt = VT_EMPTY;
        if (Window() != nullptr && GetFocus() == Window()->Handle()) {
            child->vt = VT_I4;
            child->lVal = Window()->FocusIndex() + 1;
        }
        return S_OK;
    }
    IFACEMETHODIMP get_accSelection(VARIANT* children) override
    {
        children->vt = VT_EMPTY;
        return S_OK;
    }
    IFACEMETHODIMP get_accDefaultAction(VARIANT child, BSTR* action) override
    {
        const int index = Find(child);
        if (index < 0 || !Window()->CanPressControl(index)) {
            return Empty(action);
        }
        *action = SysAllocString(L"Press");
        return S_OK;
    }
    IFACEMETHODIMP accSelect(long flags, VARIANT child) override
    {
        if (Find(child) < 0 || (flags & SELFLAG_TAKEFOCUS) == 0) {
            return E_INVALIDARG;
        }
        SetFocus(Window()->Handle());
        Window()->SetFocusIndex(child.lVal - 1, true);
        return S_OK;
    }
    IFACEMETHODIMP accLocation(long* left, long* top, long* width, long* height, VARIANT child) override
    {
        if (Window() == nullptr) {
            return RPC_E_DISCONNECTED;
        }
        RECT rect = {};
        if (const int index = Find(child); index >= 0) {
            const D2D1_RECT_F control = Window()->ControlRect(index);
            const float scale = Window()->Scale();
            rect = {
                std::lround(control.left * scale), std::lround(control.top * scale),
                std::lround(control.right * scale), std::lround(control.bottom * scale)};
        } else {
            GetClientRect(Window()->Handle(), &rect);
        }
        MapWindowPoints(Window()->Handle(), nullptr, reinterpret_cast<POINT*>(&rect), 2);
        *left = rect.left;
        *top = rect.top;
        *width = rect.right - rect.left;
        *height = rect.bottom - rect.top;
        return S_OK;
    }
    IFACEMETHODIMP accNavigate(long direction, VARIANT start, VARIANT* end) override
    {
        end->vt = VT_EMPTY;
        const long count = Window() != nullptr ? static_cast<long>(Window()->ControlCount()) : 0;
        long target = 0;
        if (IsSelf(start)) {
            target = direction == NAVDIR_FIRSTCHILD ? 1 : direction == NAVDIR_LASTCHILD ? count : 0;
        } else if (start.vt == VT_I4) {
            target = direction == NAVDIR_NEXT ? start.lVal + 1 : direction == NAVDIR_PREVIOUS ? start.lVal - 1 : 0;
        }
        if (target < 1 || target > count) {
            return S_FALSE;
        }
        end->vt = VT_I4;
        end->lVal = target;
        return S_OK;
    }
    IFACEMETHODIMP accHitTest(long x, long y, VARIANT* child) override
    {
        child->vt = VT_EMPTY;
        if (Window() == nullptr) {
            return RPC_E_DISCONNECTED;
        }
        POINT point = {x, y};
        ScreenToClient(Window()->Handle(), &point);
        RECT client = {};
        GetClientRect(Window()->Handle(), &client);
        if (!PtInRect(&client, point)) {
            return S_FALSE;
        }
        const float scale = Window()->Scale();
        child->vt = VT_I4;
        child->lVal = Window()->ControlAt(point.x / scale, point.y / scale) + 1;
        return S_OK;
    }
    IFACEMETHODIMP accDoDefaultAction(VARIANT child) override
    {
        const int index = Find(child);
        if (index < 0 || !Window()->CanPressControl(index) || !Window()->IsControlEnabled(index)) {
            return DISP_E_MEMBERNOTFOUND;
        }
        Window()->PressControl(index);
        return S_OK;
    }
    IFACEMETHODIMP put_accName(VARIANT, BSTR) override { return DISP_E_MEMBERNOTFOUND; }
    IFACEMETHODIMP put_accValue(VARIANT, BSTR) override { return DISP_E_MEMBERNOTFOUND; }

private:
    ~DrawnWindowAccessible() = default;

    [[nodiscard]] static bool IsSelf(const VARIANT& child)
    {
        return child.vt == VT_I4 && child.lVal == CHILDID_SELF;
    }
    [[nodiscard]] DrawnWindow* Window() const { return *window_; }
    // The index of a control, or -1 if it isn't one.
    [[nodiscard]] int Find(const VARIANT& child) const
    {
        const bool found = Window() != nullptr && child.vt == VT_I4 && child.lVal >= 1 &&
            child.lVal <= static_cast<long>(Window()->ControlCount());
        return found ? static_cast<int>(child.lVal) - 1 : -1;
    }
    static HRESULT Empty(BSTR* value)
    {
        *value = nullptr;
        return S_FALSE;
    }

    std::shared_ptr<DrawnWindow*> window_;
    LONG references_ = 1;
};

} // namespace

D2D1_COLOR_F Gray(float level, float alpha)
{
    return D2D1::ColorF(level, level, level, alpha);
}

bool Contains(const D2D1_RECT_F& rect, float x, float y)
{
    return x >= rect.left && x < rect.right && y >= rect.top && y < rect.bottom;
}

DrawnWindow::~DrawnWindow()
{
    *self_ = nullptr;
    ReleaseSurface();
}

bool DrawnWindow::InitializeDrawing()
{
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.GetAddressOf())) ||
        FAILED(DWriteCreateFactory(
            DWRITE_FACTORY_TYPE_SHARED,
            __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf())))) {
        return false;
    }

    ComPtr<IDWriteFontCollection> fonts;
    dwrite_->GetSystemFontCollection(&fonts);
    const auto pickFont = [&fonts](const wchar_t* preferred, const wchar_t* fallback) {
        UINT32 index = 0;
        BOOL exists = FALSE;
        const bool found =
            fonts != nullptr && SUCCEEDED(fonts->FindFamilyName(preferred, &index, &exists)) && exists;
        return found ? preferred : fallback;
    };
    const wchar_t* textFont = pickFont(L"Segoe UI Variable Text", L"Segoe UI");
    const wchar_t* titleFont = pickFont(L"Segoe UI Variable Display", L"Segoe UI");
    const wchar_t* glyphFont = pickFont(L"Segoe Fluent Icons", L"Segoe MDL2 Assets");

    const auto makeFormat = [this](
                                const wchar_t* font, float size, DWRITE_FONT_WEIGHT weight,
                                DWRITE_TEXT_ALIGNMENT alignment, ComPtr<IDWriteTextFormat>& format) {
        if (FAILED(dwrite_->CreateTextFormat(
                font, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &format))) {
            return false;
        }
        format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        format->SetTextAlignment(alignment);
        ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(dwrite_->CreateEllipsisTrimmingSign(format.Get(), &ellipsis))) {
            const DWRITE_TRIMMING trimming = {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            format->SetTrimming(&trimming, ellipsis.Get());
        }
        return true;
    };
    constexpr auto kNormal = DWRITE_FONT_WEIGHT_NORMAL;
    constexpr auto kSemibold = DWRITE_FONT_WEIGHT_SEMI_BOLD;
    constexpr auto kLeft = DWRITE_TEXT_ALIGNMENT_LEADING;
    constexpr auto kCenter = DWRITE_TEXT_ALIGNMENT_CENTER;
    if (!makeFormat(titleFont, 20, kSemibold, kLeft, titleFormat_) ||
        !makeFormat(textFont, 14, kSemibold, kLeft, headingFormat_) ||
        !makeFormat(textFont, 14, kSemibold, kCenter, headingCenterFormat_) ||
        !makeFormat(textFont, 14, kNormal, kLeft, bodyFormat_) ||
        !makeFormat(textFont, 14, kNormal, kLeft, paragraphFormat_) ||
        !makeFormat(textFont, 14, kNormal, kCenter, buttonFormat_) ||
        !makeFormat(textFont, 12, kNormal, kLeft, captionFormat_) ||
        !makeFormat(textFont, 12, kNormal, DWRITE_TEXT_ALIGNMENT_TRAILING, captionRightFormat_) ||
        !makeFormat(glyphFont, 14, kNormal, kCenter, glyphFormat_)) {
        return false;
    }

    paragraphFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);

    UpdateTheme();
    return true;
}

LRESULT DrawnWindow::GetAccessibleObject(WPARAM wParam)
{
    auto* accessible = new DrawnWindowAccessible(self_);
    const LRESULT result = LresultFromObject(IID_IAccessible, wParam, static_cast<IAccessible*>(accessible));
    accessible->Release();
    return result;
}

void DrawnWindow::UpdateTheme()
{
    palette_ = MakePalette();
    ApplyDarkTitleBar(hwnd_, IsSystemDarkModeEnabled());

    // Mica needs Windows 11 22H2; anything older refuses the attribute and
    // gets the solid background instead.
    constexpr DWORD kSystemBackdropType = 38; // DWMWA_SYSTEMBACKDROP_TYPE
    const int type = IsHighContrastEnabled() ? 1 /* none */ : 2 /* Mica */;
    const bool accepted = SUCCEEDED(DwmSetWindowAttribute(hwnd_, kSystemBackdropType, &type, sizeof(type)));
    backdrop_ = accepted && type == 2;
    const MARGINS margins = backdrop_ ? MARGINS{-1, -1, -1, -1} : MARGINS{};
    if (FAILED(DwmExtendFrameIntoClientArea(hwnd_, &margins))) {
        backdrop_ = false;
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

D2D1_SIZE_F DrawnWindow::ClientSize() const
{
    RECT client = {};
    GetClientRect(hwnd_, &client);
    const float scale = Scale();
    return D2D1::SizeF(client.right / scale, client.bottom / scale);
}

void DrawnWindow::ReleaseSurface()
{
    if (surfaceDc_ != nullptr) {
        SelectObject(surfaceDc_, oldSurface_);
        DeleteObject(surface_);
        DeleteDC(surfaceDc_);
        surfaceDc_ = nullptr;
    }
}

// Draws off-screen and copies the result, alpha included, so that Mica shows
// through wherever nothing opaque was drawn.
void DrawnWindow::Paint()
{
    PAINTSTRUCT paint = {};
    HDC dc = BeginPaint(hwnd_, &paint);
    RECT client = {};
    GetClientRect(hwnd_, &client);
    if (client.right <= 0 || client.bottom <= 0) {
        EndPaint(hwnd_, &paint);
        return;
    }

    if (surfaceDc_ == nullptr || surfaceSize_.cx != client.right || surfaceSize_.cy != client.bottom) {
        ReleaseSurface();
        BITMAPINFO info = {};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = client.right;
        info.bmiHeader.biHeight = -client.bottom;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        surface_ = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (surface_ == nullptr) {
            EndPaint(hwnd_, &paint);
            return;
        }
        surfaceDc_ = CreateCompatibleDC(dc);
        oldSurface_ = SelectObject(surfaceDc_, surface_);
        surfaceSize_ = {client.right, client.bottom};
    }

    if (target_ == nullptr) {
        const D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (SUCCEEDED(d2d_->CreateDCRenderTarget(&properties, &target_))) {
            target_->CreateSolidColorBrush(Gray(0), &brush_);
            // ClearType can't blend onto a transparent background.
            target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        }
    }

    if (target_ != nullptr && brush_ != nullptr && SUCCEEDED(target_->BindDC(surfaceDc_, &client))) {
        const float dpi = static_cast<float>(GetDpiForWindow(hwnd_));
        target_->SetDpi(dpi, dpi);
        target_->BeginDraw();
        Draw(ClientSize());
        if (target_->EndDraw() == D2DERR_RECREATE_TARGET) {
            brush_.Reset();
            target_.Reset();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        GdiFlush();
        BitBlt(dc, 0, 0, client.right, client.bottom, surfaceDc_, 0, 0, SRCCOPY);
    }
    EndPaint(hwnd_, &paint);
}

void DrawnWindow::FillRounded(const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color)
{
    brush_->SetColor(color);
    target_->FillRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), brush_.Get());
}

void DrawnWindow::StrokeRounded(const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color, float width)
{
    const float inset = width / 2;
    brush_->SetColor(color);
    target_->DrawRoundedRectangle(
        D2D1::RoundedRect(
            {rect.left + inset, rect.top + inset, rect.right - inset, rect.bottom - inset}, radius, radius),
        brush_.Get(),
        width);
}

void DrawnWindow::DrawString(
    const std::wstring& text, IDWriteTextFormat* format, const D2D1_RECT_F& rect, const D2D1_COLOR_F& color)
{
    brush_->SetColor(color);
    target_->DrawText(
        text.c_str(),
        static_cast<UINT32>(text.size()),
        format,
        rect,
        brush_.Get(),
        D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
}

void DrawnWindow::DrawButton(
    const D2D1_RECT_F& rect, const wchar_t* glyph, const wchar_t* label, const ButtonState& state)
{
    D2D1_COLOR_F text = palette_.text;
    if (state.primary && state.enabled) {
        D2D1_COLOR_F fill = palette_.accent;
        fill.a = state.pressed ? 0.8f : state.hover ? 0.9f : 1.0f;
        FillRounded(rect, 4, fill);
        text = palette_.accentText;
    } else {
        FillRounded(
            rect,
            4,
            !state.enabled      ? palette_.buttonPressed
                : state.pressed ? palette_.buttonPressed
                : state.hover   ? palette_.buttonHover
                                : palette_.button);
        StrokeRounded(rect, 4, palette_.buttonBorder);
        if (!state.enabled) {
            text = palette_.disabledText;
        } else if (state.pressed) {
            text = palette_.secondaryText;
        }
    }

    if (label == nullptr) {
        DrawString(glyph, glyphFormat_.Get(), rect, text);
    } else if (glyph != nullptr) {
        DrawString(glyph, glyphFormat_.Get(), {rect.left + 8, rect.top, rect.left + 28, rect.bottom}, text);
        DrawString(label, bodyFormat_.Get(), {rect.left + 34, rect.top, rect.right, rect.bottom}, text);
    } else {
        DrawString(label, buttonFormat_.Get(), rect, text);
    }
}

void DrawnWindow::DrawFocus(const D2D1_RECT_F& rect)
{
    StrokeRounded({rect.left - 3, rect.top - 3, rect.right + 3, rect.bottom + 3}, 6, palette_.text, 2);
}

void DrawnWindow::DrawFooter(D2D1_SIZE_F size)
{
    const float top = size.height - kFooterHeight;
    brush_->SetColor(palette_.footer);
    target_->FillRectangle({0, top, size.width, size.height}, brush_.Get());
    brush_->SetColor(palette_.cardBorder);
    target_->FillRectangle({0, top, size.width, top + 1}, brush_.Get());
}

int ButtonWindow::ControlAt(float x, float y) const
{
    for (int i = 0; i < ControlCount(); ++i) {
        if (Contains(ControlRect(i), x, y)) {
            return i;
        }
    }
    return -1;
}

void ButtonWindow::SetFocusIndex(int index, bool)
{
    focus_ = index;
    NotifyWinEvent(EVENT_OBJECT_FOCUS, hwnd_, OBJID_CLIENT, index + 1);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void ButtonWindow::SetHover(int hover)
{
    if (hover != hover_) {
        hover_ = hover;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

ButtonState ButtonWindow::StateOf(int index) const
{
    ButtonState state;
    state.hover = hover_ == index && (pressed_ < 0 || pressed_ == index);
    state.pressed = state.hover && pressed_ == index;
    return state;
}

void ButtonWindow::DrawFocusedControl()
{
    if (showFocus_ && GetFocus() == hwnd_) {
        DrawFocus(ControlRect(focus_));
    }
}

bool ButtonWindow::OnKeyDown(WPARAM key, LPARAM)
{
    int step = 1;
    switch (key) {
    case VK_ESCAPE:
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        return true;
    case VK_SPACE:
    case VK_RETURN:
        PressControl(focus_);
        return true;
    case VK_TAB:
        step = GetKeyState(VK_SHIFT) < 0 ? -1 : 1;
        break;
    case VK_LEFT:
    case VK_UP:
        step = -1;
        break;
    case VK_RIGHT:
    case VK_DOWN:
        break;
    default:
        return false;
    }
    showFocus_ = true;
    SetFocusIndex((focus_ + step + ControlCount()) % ControlCount(), true);
    return true;
}

LRESULT ButtonWindow::HandleMessage(UINT message, WPARAM wParam, LPARAM lParam)
{
    const float x = GET_X_LPARAM(lParam) / Scale();
    const float y = GET_Y_LPARAM(lParam) / Scale();

    switch (message) {
    case WM_PAINT:
        Paint();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_DPICHANGED: {
        const auto* rect = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(
            hwnd_, nullptr, rect->left, rect->top, rect->right - rect->left, rect->bottom - rect->top,
            SWP_NOZORDER | SWP_NOACTIVATE);
        OnScaleChanged();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case WM_THEMECHANGED:
    case WM_DWMCOLORIZATIONCOLORCHANGED:
        UpdateTheme();
        break;
    case WM_TIMER:
        OnTimer(wParam);
        return 0;
    case WM_MOUSEMOVE:
        if (!trackingMouse_) {
            TRACKMOUSEEVENT track = {sizeof(track), TME_LEAVE, hwnd_, 0};
            trackingMouse_ = TrackMouseEvent(&track) != FALSE;
        }
        SetHover(ControlAt(x, y));
        return 0;
    case WM_MOUSELEAVE:
        trackingMouse_ = false;
        SetHover(-1);
        return 0;
    case WM_LBUTTONDOWN: {
        const int control = ControlAt(x, y);
        if (control >= 0) {
            showFocus_ = false;
            pressed_ = control;
            SetHover(control);
            SetCapture(hwnd_);
            SetFocusIndex(control, false);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        const int pressed = pressed_;
        if (pressed >= 0) {
            ReleaseCapture(); // Resets pressed_.
            if (ControlAt(x, y) == pressed) {
                PressControl(pressed);
            }
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
        pressed_ = -1;
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (OnKeyDown(wParam, lParam)) {
            return 0;
        }
        break;
    case WM_SETFOCUS:
        NotifyWinEvent(EVENT_OBJECT_FOCUS, hwnd_, OBJID_CLIENT, focus_ + 1);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_KILLFOCUS:
        OnFocusLost();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_GETOBJECT:
        if (static_cast<LONG>(lParam) == OBJID_CLIENT) {
            return GetAccessibleObject(wParam);
        }
        break;
    default:
        break;
    }
    return DefWindowProcW(hwnd_, message, wParam, lParam);
}

HWND CreateCenteredWindow(
    HINSTANCE instance, HWND owner, const wchar_t* className, WNDPROC proc, const wchar_t* title, DWORD style,
    float width, float height)
{
    WNDCLASSEXW windowClass = {};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = proc;
    windowClass.hInstance = instance;
    windowClass.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP_ICON));
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.lpszClassName = className;
    RegisterClassExW(&windowClass); // Fails harmlessly if already registered.

    // Centered on the monitor the user is working on.
    POINT cursor = {};
    GetCursorPos(&cursor);
    const HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitorInfo = {};
    monitorInfo.cbSize = sizeof(monitorInfo);
    GetMonitorInfoW(monitor, &monitorInfo);
    UINT dpiX = USER_DEFAULT_SCREEN_DPI;
    UINT dpiY = USER_DEFAULT_SCREEN_DPI;
    GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY);

    constexpr DWORD kExStyle = WS_EX_TOPMOST;
    const float scale = dpiX / 96.0f;
    RECT rect = {0, 0, std::lround(width * scale), std::lround(height * scale)};
    AdjustWindowRectExForDpi(&rect, style, FALSE, kExStyle, dpiX);
    const RECT& work = monitorInfo.rcWork;
    const int windowWidth = std::min(rect.right - rect.left, work.right - work.left);
    const int windowHeight = std::min(rect.bottom - rect.top, work.bottom - work.top);

    return CreateWindowExW(
        kExStyle,
        className,
        title,
        style,
        work.left + (work.right - work.left - windowWidth) / 2,
        work.top + (work.bottom - work.top - windowHeight) / 2,
        windowWidth,
        windowHeight,
        owner,
        nullptr,
        instance,
        nullptr);
}
