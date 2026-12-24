#define NOMINMAX

#include "ManageWindow.h"

#include "AlwaysOnTop/Shared.h"
#include "ManagedWindows.h"
#include "Theme.h"
#include "resource.h"

#include <windowsx.h>

#include <initguid.h>

#include <d2d1.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <oleacc.h>
#include <propkey.h>
#include <propsys.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <shlobj.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;

constexpr wchar_t kClassName[] = L"AlwaysOnTopManageWindow";
constexpr UINT_PTR kRefreshTimerId = 1;
constexpr UINT kRefreshIntervalMs = 500;
constexpr UINT_PTR kAnimationTimerId = 2;
constexpr UINT kAnimationIntervalMs = 15;

// Shared by Segoe Fluent Icons (Windows 11) and Segoe MDL2 Assets (Windows 10).
constexpr wchar_t kShowGlyph[] = L"\xE890";
constexpr wchar_t kUnpinGlyph[] = L"\xE77A";

// Everything below is in device-independent pixels.
constexpr float kInitialWidth = 540;
constexpr float kInitialHeight = 560;
constexpr float kMinWidth = 440;
constexpr float kMinHeight = 300;
constexpr float kMargin = 20;
constexpr float kPinnedTop = 44;
constexpr float kRowHeight = 60;
constexpr float kRowStep = 64;
constexpr float kEmptyHeight = 60;
constexpr float kFooterHeight = 64;
constexpr float kButtonWidth = 86;
constexpr float kButtonHeight = 32;
constexpr float kIconSize = 28;

struct Palette {
    D2D1_COLOR_F background;
    D2D1_COLOR_F card;
    D2D1_COLOR_F heldCard;
    D2D1_COLOR_F cardBorder;
    D2D1_COLOR_F footer;
    D2D1_COLOR_F text;
    D2D1_COLOR_F secondaryText;
    D2D1_COLOR_F button;
    D2D1_COLOR_F buttonHover;
    D2D1_COLOR_F buttonPressed;
    D2D1_COLOR_F buttonBorder;
    D2D1_COLOR_F accent;
    D2D1_COLOR_F accentText;
    D2D1_COLOR_F disabledText;
};

[[nodiscard]] D2D1_COLOR_F Gray(float level, float alpha = 1)
{
    return D2D1::ColorF(level, level, level, alpha);
}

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

// Premultiplied BGRA, top row first.
struct IconPixels {
    UINT width = 0;
    UINT height = 0;
    std::vector<DWORD> pixels;
};

struct Row {
    HWND window = nullptr;
    std::wstring title;
    std::wstring app;
    bool pinned = false;
    bool hidden = false;
    bool inTray = false;
    std::shared_ptr<const IconPixels> icon;
    float y = 0; // Current top, which slides towards its place in the list.
};

enum class ElementKind { Grip, Show, Unpin, RestoreAll };

// Something that can be clicked, focused and read out.
struct Element {
    ElementKind kind;
    HWND window;
    D2D1_RECT_F rect;
};

[[nodiscard]] bool SameElement(const Element& a, const Element& b)
{
    return a.kind == b.kind && a.window == b.window;
}

[[nodiscard]] bool Contains(const D2D1_RECT_F& rect, float x, float y)
{
    return x >= rect.left && x < rect.right && y >= rect.top && y < rect.bottom;
}

[[nodiscard]] std::shared_ptr<const IconPixels> LoadIconPixels(IShellItem* item, int size)
{
    ComPtr<IShellItemImageFactory> factory;
    HBITMAP bitmap = nullptr;
    if (item == nullptr || FAILED(item->QueryInterface(IID_PPV_ARGS(&factory))) ||
        FAILED(factory->GetImage({size, size}, SIIGBF_ICONONLY, &bitmap))) {
        return nullptr;
    }

    auto icon = std::make_shared<IconPixels>();
    BITMAP info = {};
    GetObjectW(bitmap, sizeof(info), &info);
    icon->width = static_cast<UINT>(info.bmWidth);
    icon->height = static_cast<UINT>(std::abs(info.bmHeight));
    icon->pixels.resize(static_cast<size_t>(icon->width) * icon->height);

    BITMAPINFO format = {};
    format.bmiHeader.biSize = sizeof(format.bmiHeader);
    format.bmiHeader.biWidth = info.bmWidth;
    format.bmiHeader.biHeight = -static_cast<LONG>(icon->height);
    format.bmiHeader.biPlanes = 1;
    format.bmiHeader.biBitCount = 32;
    format.bmiHeader.biCompression = BI_RGB;
    HDC dc = GetDC(nullptr);
    const int lines = GetDIBits(dc, bitmap, 0, icon->height, icon->pixels.data(), &format, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    DeleteObject(bitmap);
    return lines != 0 ? icon : nullptr;
}

// Store apps all live in a window belonging to ApplicationFrameHost.exe, so
// their name and icon have to come from the app's own shell entry.
[[nodiscard]] ComPtr<IShellItem> GetStoreAppItem(HWND hwnd)
{
    wchar_t className[64] = {};
    GetClassNameW(hwnd, className, static_cast<int>(std::size(className)));
    if (wcscmp(className, L"ApplicationFrameWindow") != 0) {
        return nullptr;
    }

    ComPtr<IPropertyStore> store;
    PROPVARIANT id;
    PropVariantInit(&id);
    ComPtr<IShellItem> item;
    if (SUCCEEDED(SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&store))) &&
        SUCCEEDED(store->GetValue(PKEY_AppUserModel_ID, &id)) && id.vt == VT_LPWSTR) {
        const std::wstring path = std::wstring(L"shell:AppsFolder\\") + id.pwszVal;
        SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
    }
    PropVariantClear(&id);
    return item;
}

void LoadAppDetails(Row& row, int iconSize)
{
    ComPtr<IShellItem> item = GetStoreAppItem(row.window);
    if (item != nullptr) {
        PWSTR name = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &name))) {
            row.app = name;
            CoTaskMemFree(name);
        }
    } else {
        const std::wstring path = GetWindowProcessPath(row.window);
        row.app = GetProcessDisplayName(path);
        if (!path.empty()) {
            SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
        }
    }
    row.icon = LoadIconPixels(item.Get(), iconSize);
}

class ManageWindow {
public:
    ManageWindow(HWND hwnd, HWND owner) : hwnd_(hwnd), owner_(owner) {}
    ~ManageWindow() { ReleaseSurface(); }

    ManageWindow(const ManageWindow&) = delete;
    ManageWindow& operator=(const ManageWindow&) = delete;

    [[nodiscard]] bool Initialize();
    LRESULT HandleMessage(UINT message, WPARAM wParam, LPARAM lParam);

    // For the accessibility object.
    [[nodiscard]] HWND Handle() const { return hwnd_; }
    [[nodiscard]] const std::vector<Element>& Elements() const { return elements_; }
    [[nodiscard]] int FocusIndex() const;
    [[nodiscard]] std::wstring ElementName(const Element& element) const;
    [[nodiscard]] bool IsEnabled(const Element& element) const
    {
        return element.kind != ElementKind::RestoreAll || !rows_.empty();
    }
    [[nodiscard]] bool IsOnScreen(const Element& element) const
    {
        return element.kind == ElementKind::RestoreAll ||
            (element.rect.bottom > 0 && element.rect.top < ViewportHeight());
    }
    [[nodiscard]] RECT ScreenRect(const Element& element) const;
    [[nodiscard]] int ElementAt(float x, float y) const;
    void SetFocusIndex(int index, bool reveal);
    void Invoke(Element element);

private:
    [[nodiscard]] float Scale() const { return GetDpiForWindow(hwnd_) / 96.0f; }
    [[nodiscard]] D2D1_SIZE_F ClientSize() const;
    [[nodiscard]] float ViewportHeight() const { return ClientSize().height - kFooterHeight; }
    [[nodiscard]] int PinnedCount() const;
    [[nodiscard]] float HiddenTop() const;
    [[nodiscard]] float ContentHeight() const;
    [[nodiscard]] float TargetY(size_t index) const;
    [[nodiscard]] Row* FindRow(HWND window);

    void UpdateTheme();
    void Refresh();
    void Layout();
    void ScrollTo(float offset);
    void MoveFocusedRow(int steps);
    void StartAnimation();
    void Animate();
    void UpdateDrag();
    void EndDrag(bool commit);

    void OnMouseMove(float x, float y);
    void OnMouseDown(float x, float y);
    void OnMouseUp(float x, float y);
    bool OnKeyDown(WPARAM key);

    void Paint();
    void ReleaseSurface();
    void Draw(D2D1_SIZE_F size);
    void DrawRow(const Row& row);
    void DrawButton(const Element& element, const wchar_t* glyph, const wchar_t* label);
    void DrawString(
        const std::wstring& text, IDWriteTextFormat* format, const D2D1_RECT_F& rect, const D2D1_COLOR_F& color);
    void FillRounded(const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color);
    void StrokeRounded(const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color, float width = 1);

    HWND hwnd_;
    HWND owner_;
    Palette palette_ = {};
    bool backdrop_ = false;

    std::vector<Row> rows_; // Pinned ones first, topmost first.
    std::vector<Element> elements_;
    Element focus_ = {ElementKind::RestoreAll, nullptr, {}};
    int lastFocusIndex_ = 0;
    bool showFocus_ = false;
    bool animate_ = true; // The system's "animation effects" setting.
    int hover_ = -1;
    bool trackingMouse_ = false;
    bool pressing_ = false;
    Element pressed_ = {};
    float scroll_ = 0;

    HWND dragged_ = nullptr;
    int dragStartIndex_ = 0;
    float dragOffset_ = 0;
    float mouseX_ = 0;
    float mouseY_ = 0;

    ComPtr<ID2D1Factory> d2d_;
    ComPtr<IDWriteFactory> dwrite_;
    ComPtr<ID2D1DCRenderTarget> target_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<IDWriteTextFormat> titleFormat_;
    ComPtr<IDWriteTextFormat> headingFormat_;
    ComPtr<IDWriteTextFormat> bodyFormat_;
    ComPtr<IDWriteTextFormat> buttonFormat_;
    ComPtr<IDWriteTextFormat> captionFormat_;
    ComPtr<IDWriteTextFormat> captionRightFormat_;
    ComPtr<IDWriteTextFormat> glyphFormat_;
    HDC surfaceDc_ = nullptr;
    HBITMAP surface_ = nullptr;
    HGDIOBJ oldSurface_ = nullptr;
    SIZE surfaceSize_ = {};
};

std::unique_ptr<ManageWindow> g_manage;

// Exposes the drawn controls to screen readers. Child ids are 1-based indexes
// into ManageWindow::Elements().
class ManageAccessible final : public IAccessible {
public:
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
        if (g_manage == nullptr) {
            return RPC_E_DISCONNECTED;
        }
        return AccessibleObjectFromWindow(
            g_manage->Handle(), static_cast<DWORD>(OBJID_WINDOW), IID_IDispatch, reinterpret_cast<void**>(parent));
    }
    IFACEMETHODIMP get_accChildCount(long* count) override
    {
        *count = g_manage != nullptr ? static_cast<long>(g_manage->Elements().size()) : 0;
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
            *name = SysAllocString(L"Manage Windows");
            return S_OK;
        }
        const Element* element = Find(child);
        if (element == nullptr) {
            return E_INVALIDARG;
        }
        *name = SysAllocString(g_manage->ElementName(*element).c_str());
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
        const Element* element = Find(child);
        if (element == nullptr) {
            return IsSelf(child) ? S_OK : E_INVALIDARG;
        }
        if (!g_manage->IsEnabled(*element)) {
            state->lVal = STATE_SYSTEM_UNAVAILABLE;
        } else if (child.lVal == g_manage->FocusIndex() + 1 && GetFocus() == g_manage->Handle()) {
            state->lVal |= STATE_SYSTEM_FOCUSED;
        }
        if (!g_manage->IsOnScreen(*element)) {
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
        if (g_manage != nullptr && GetFocus() == g_manage->Handle()) {
            child->vt = VT_I4;
            child->lVal = g_manage->FocusIndex() + 1;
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
        const Element* element = Find(child);
        if (element == nullptr || element->kind == ElementKind::Grip) {
            return Empty(action);
        }
        *action = SysAllocString(L"Press");
        return S_OK;
    }
    IFACEMETHODIMP accSelect(long flags, VARIANT child) override
    {
        if (Find(child) == nullptr || (flags & SELFLAG_TAKEFOCUS) == 0) {
            return E_INVALIDARG;
        }
        SetFocus(g_manage->Handle());
        g_manage->SetFocusIndex(child.lVal - 1, true);
        return S_OK;
    }
    IFACEMETHODIMP accLocation(long* left, long* top, long* width, long* height, VARIANT child) override
    {
        if (g_manage == nullptr) {
            return RPC_E_DISCONNECTED;
        }
        RECT rect = {};
        if (const Element* element = Find(child)) {
            rect = g_manage->ScreenRect(*element);
        } else {
            GetClientRect(g_manage->Handle(), &rect);
            MapWindowPoints(g_manage->Handle(), nullptr, reinterpret_cast<POINT*>(&rect), 2);
        }
        *left = rect.left;
        *top = rect.top;
        *width = rect.right - rect.left;
        *height = rect.bottom - rect.top;
        return S_OK;
    }
    IFACEMETHODIMP accNavigate(long direction, VARIANT start, VARIANT* end) override
    {
        end->vt = VT_EMPTY;
        const long count = g_manage != nullptr ? static_cast<long>(g_manage->Elements().size()) : 0;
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
        if (g_manage == nullptr) {
            return RPC_E_DISCONNECTED;
        }
        POINT point = {x, y};
        ScreenToClient(g_manage->Handle(), &point);
        RECT client = {};
        GetClientRect(g_manage->Handle(), &client);
        if (!PtInRect(&client, point)) {
            return S_FALSE;
        }
        const float scale = GetDpiForWindow(g_manage->Handle()) / 96.0f;
        child->vt = VT_I4;
        child->lVal = g_manage->ElementAt(point.x / scale, point.y / scale) + 1;
        return S_OK;
    }
    IFACEMETHODIMP accDoDefaultAction(VARIANT child) override
    {
        const Element* element = Find(child);
        if (element == nullptr || element->kind == ElementKind::Grip || !g_manage->IsEnabled(*element)) {
            return DISP_E_MEMBERNOTFOUND;
        }
        g_manage->Invoke(*element);
        return S_OK;
    }
    IFACEMETHODIMP put_accName(VARIANT, BSTR) override { return DISP_E_MEMBERNOTFOUND; }
    IFACEMETHODIMP put_accValue(VARIANT, BSTR) override { return DISP_E_MEMBERNOTFOUND; }

private:
    ~ManageAccessible() = default;

    [[nodiscard]] static bool IsSelf(const VARIANT& child)
    {
        return child.vt == VT_I4 && child.lVal == CHILDID_SELF;
    }
    [[nodiscard]] static const Element* Find(const VARIANT& child)
    {
        if (g_manage == nullptr || child.vt != VT_I4 || child.lVal < 1 ||
            child.lVal > static_cast<long>(g_manage->Elements().size())) {
            return nullptr;
        }
        return &g_manage->Elements()[static_cast<size_t>(child.lVal) - 1];
    }
    static HRESULT Empty(BSTR* value)
    {
        *value = nullptr;
        return S_FALSE;
    }

    LONG references_ = 1;
};

bool ManageWindow::Initialize()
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
        !makeFormat(textFont, 14, kNormal, kLeft, bodyFormat_) ||
        !makeFormat(textFont, 14, kNormal, kCenter, buttonFormat_) ||
        !makeFormat(textFont, 12, kNormal, kLeft, captionFormat_) ||
        !makeFormat(textFont, 12, kNormal, DWRITE_TEXT_ALIGNMENT_TRAILING, captionRightFormat_) ||
        !makeFormat(glyphFont, 14, kNormal, kCenter, glyphFormat_)) {
        return false;
    }

    UpdateTheme();
    Refresh();
    if (!elements_.empty()) {
        focus_ = elements_.front();
    }
    SetTimer(hwnd_, kRefreshTimerId, kRefreshIntervalMs, nullptr);
    return true;
}

void ManageWindow::UpdateTheme()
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

D2D1_SIZE_F ManageWindow::ClientSize() const
{
    RECT client = {};
    GetClientRect(hwnd_, &client);
    const float scale = Scale();
    return D2D1::SizeF(client.right / scale, client.bottom / scale);
}

int ManageWindow::PinnedCount() const
{
    return static_cast<int>(std::count_if(rows_.begin(), rows_.end(), [](const Row& row) { return row.pinned; }));
}

float ManageWindow::HiddenTop() const
{
    const int pinned = PinnedCount();
    const float pinnedHeight = pinned == 0 ? kEmptyHeight : pinned * kRowStep - (kRowStep - kRowHeight);
    return kPinnedTop + pinnedHeight + 48;
}

float ManageWindow::ContentHeight() const
{
    const int pinned = PinnedCount();
    const int hidden = static_cast<int>(rows_.size()) - pinned;
    return hidden == 0 ? HiddenTop() - 48 + 16 : HiddenTop() + hidden * kRowStep + 12;
}

float ManageWindow::TargetY(size_t index) const
{
    const size_t pinned = static_cast<size_t>(PinnedCount());
    return index < pinned ? kPinnedTop + index * kRowStep : HiddenTop() + (index - pinned) * kRowStep;
}

Row* ManageWindow::FindRow(HWND window)
{
    const auto row = std::find_if(rows_.begin(), rows_.end(), [window](const Row& r) { return r.window == window; });
    return row != rows_.end() ? &*row : nullptr;
}

// Picks up anything that changed since last time, including from outside.
void ManageWindow::Refresh()
{
    if (dragged_ != nullptr) {
        return;
    }

    std::vector<Row> rows;
    bool changed = false;
    for (HWND window : CollectManagedWindows()) {
        const Row* known = FindRow(window);
        Row row = known != nullptr ? *known : Row{};
        row.window = window;
        wchar_t title[256] = {};
        GetWindowTextW(window, title, static_cast<int>(std::size(title)));
        row.title = title;
        row.pinned = IsPinned(window);
        row.hidden = IsHidden(window);
        row.inTray = IsHiddenInTray(window);
        if (known == nullptr) {
            LoadAppDetails(row, static_cast<int>(std::ceil(kIconSize * Scale())));
            row.y = -1;
        }
        changed = changed || known == nullptr || known->title != row.title || known->pinned != row.pinned ||
            known->hidden != row.hidden || known->inTray != row.inTray;
        rows.push_back(std::move(row));
    }
    std::stable_partition(rows.begin(), rows.end(), [](const Row& row) { return row.pinned; });

    changed = changed || rows.size() != rows_.size() ||
        !std::equal(rows.begin(), rows.end(), rows_.begin(), [](const Row& a, const Row& b) {
            return a.window == b.window;
        });
    if (!changed && !elements_.empty()) {
        return;
    }

    rows_ = std::move(rows);
    for (size_t i = 0; i < rows_.size(); ++i) {
        if (rows_[i].y < 0) {
            rows_[i].y = TargetY(i);
        }
    }
    Layout();
    StartAnimation();
    NotifyWinEvent(EVENT_OBJECT_REORDER, hwnd_, OBJID_CLIENT, CHILDID_SELF);
}

void ManageWindow::Layout()
{
    const D2D1_SIZE_F size = ClientSize();
    const float viewport = size.height - kFooterHeight;
    scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, ContentHeight() - viewport));

    elements_.clear();
    for (const Row& row : rows_) {
        const float top = row.y - scroll_;
        float right = size.width - kMargin - 12;
        const float buttonTop = top + (kRowHeight - kButtonHeight) / 2;
        const auto nextButton = [&right, buttonTop] {
            const D2D1_RECT_F rect = {right - kButtonWidth, buttonTop, right, buttonTop + kButtonHeight};
            right -= kButtonWidth + 8;
            return rect;
        };
        if (row.pinned) {
            const D2D1_RECT_F unpin = nextButton();
            elements_.push_back({ElementKind::Grip, row.window, {kMargin + 6, top + 8, kMargin + 34, top + 52}});
            if (row.hidden) {
                elements_.push_back({ElementKind::Show, row.window, nextButton()});
            }
            elements_.push_back({ElementKind::Unpin, row.window, unpin});
        } else {
            elements_.push_back({ElementKind::Show, row.window, nextButton()});
        }
    }
    const float footerTop = viewport + (kFooterHeight - kButtonHeight) / 2;
    elements_.push_back(
        {ElementKind::RestoreAll,
         nullptr,
         {size.width - kMargin - 112, footerTop, size.width - kMargin, footerTop + kButtonHeight}});

    // If the focused control went away, focus whatever took its place.
    const auto focused = std::find_if(
        elements_.begin(), elements_.end(), [this](const Element& e) { return SameElement(e, focus_); });
    if (focused == elements_.end()) {
        lastFocusIndex_ = std::min(lastFocusIndex_, static_cast<int>(elements_.size()) - 1);
        focus_ = elements_[lastFocusIndex_];
        if (GetFocus() == hwnd_) {
            NotifyWinEvent(EVENT_OBJECT_FOCUS, hwnd_, OBJID_CLIENT, lastFocusIndex_ + 1);
        }
    } else {
        lastFocusIndex_ = static_cast<int>(focused - elements_.begin());
    }
    hover_ = trackingMouse_ ? ElementAt(mouseX_, mouseY_) : -1;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

int ManageWindow::FocusIndex() const
{
    return lastFocusIndex_;
}

std::wstring ManageWindow::ElementName(const Element& element) const
{
    if (element.kind == ElementKind::RestoreAll) {
        return L"Restore all";
    }
    const auto row = std::find_if(
        rows_.begin(), rows_.end(), [&element](const Row& r) { return r.window == element.window; });
    if (row == rows_.end()) {
        return {};
    }
    switch (element.kind) {
    case ElementKind::Show:
        return L"Show " + row->title;
    case ElementKind::Unpin:
        return L"Unpin " + row->title;
    default:
        return row->title + (row->hidden ? L", hidden, " : L", ") + std::to_wstring(row - rows_.begin() + 1) +
            L" of " + std::to_wstring(PinnedCount()) + L" on top. Press up or down arrow to move.";
    }
}

RECT ManageWindow::ScreenRect(const Element& element) const
{
    const float scale = Scale();
    RECT rect = {
        std::lround(element.rect.left * scale),
        std::lround(element.rect.top * scale),
        std::lround(element.rect.right * scale),
        std::lround(element.rect.bottom * scale)};
    MapWindowPoints(hwnd_, nullptr, reinterpret_cast<POINT*>(&rect), 2);
    return rect;
}

int ManageWindow::ElementAt(float x, float y) const
{
    const bool inFooter = y >= ViewportHeight();
    for (size_t i = 0; i < elements_.size(); ++i) {
        if ((elements_[i].kind == ElementKind::RestoreAll) == inFooter && Contains(elements_[i].rect, x, y)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void ManageWindow::SetFocusIndex(int index, bool reveal)
{
    lastFocusIndex_ = index;
    focus_ = elements_[index];
    if (reveal && focus_.window != nullptr) {
        const D2D1_RECT_F rect = focus_.rect;
        if (rect.top < 16) {
            // The first row also brings the heading back into view.
            ScrollTo(rows_.front().window == focus_.window ? 0 : scroll_ + rect.top - 16);
        } else if (rect.bottom > ViewportHeight() - 16) {
            ScrollTo(scroll_ + rect.bottom - ViewportHeight() + 16);
        }
    }
    NotifyWinEvent(EVENT_OBJECT_FOCUS, hwnd_, OBJID_CLIENT, index + 1);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void ManageWindow::ScrollTo(float offset)
{
    scroll_ = offset;
    Layout();
}

void ManageWindow::Invoke(Element element)
{
    if (!IsEnabled(element)) {
        return;
    }

    bool unhid = false;
    const auto show = [&unhid](HWND window) {
        if (IsHidden(window)) {
            UnhideWindow(window);
            unhid = true;
        }
    };

    switch (element.kind) {
    case ElementKind::Show:
        show(element.window);
        break;
    case ElementKind::Unpin:
        UnpinWindow(element.window);
        break;
    case ElementKind::RestoreAll:
        for (const Row& row : rows_) {
            if (row.pinned) {
                UnpinWindow(row.window);
            }
            show(row.window);
        }
        break;
    default:
        return;
    }

    if (unhid) {
        // Drops the tray icons of windows that no longer need one.
        PostMessageW(owner_, RegisterWindowMessageW(kHiddenStateChangedMessageName), 0, 0);
    }
    Refresh();
}

void ManageWindow::MoveFocusedRow(int steps)
{
    if (!MovePinnedWindow(focus_.window, steps)) {
        MessageBeep(MB_ICONWARNING);
    }
    Refresh();
    SetFocusIndex(lastFocusIndex_, true);
}

void ManageWindow::StartAnimation()
{
    BOOL animations = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0);
    animate_ = animations != FALSE;
    SetTimer(hwnd_, kAnimationTimerId, kAnimationIntervalMs, nullptr);
    if (!animate_) {
        Animate(); // Rows go straight to their places.
    }
}

void ManageWindow::Animate()
{
    if (dragged_ != nullptr) {
        // Holding a row near an edge scrolls the list.
        const float viewport = ViewportHeight();
        const float step = mouseY_ < 24 ? -6.0f : mouseY_ > viewport - 24 ? 6.0f : 0.0f;
        if (step != 0) {
            scroll_ = std::clamp(scroll_ + step, 0.0f, std::max(0.0f, ContentHeight() - viewport));
            UpdateDrag();
        }
    }

    bool moving = false;
    for (size_t i = 0; i < rows_.size(); ++i) {
        Row& row = rows_[i];
        if (row.window == dragged_) {
            continue;
        }
        const float distance = TargetY(i) - row.y;
        if (!animate_ || std::abs(distance) < 0.5f) {
            row.y += distance;
        } else {
            row.y += distance * 0.35f;
            moving = true;
        }
    }
    if (!moving && dragged_ == nullptr) {
        KillTimer(hwnd_, kAnimationTimerId);
    }
    Layout();
}

void ManageWindow::UpdateDrag()
{
    Row* row = FindRow(dragged_);
    if (row == nullptr) {
        return;
    }

    const int last = PinnedCount() - 1;
    row->y = std::clamp(mouseY_ + scroll_ - dragOffset_, kPinnedTop, kPinnedTop + last * kRowStep);
    const int from = static_cast<int>(row - rows_.data());
    const int to = std::clamp(static_cast<int>(std::lround((row->y - kPinnedTop) / kRowStep)), 0, last);
    const auto begin = rows_.begin();
    if (to < from) {
        std::rotate(begin + to, begin + from, begin + from + 1);
    } else if (to > from) {
        std::rotate(begin + from, begin + from + 1, begin + to + 1);
    }
    Layout();
}

void ManageWindow::EndDrag(bool commit)
{
    const HWND window = dragged_;
    if (window == nullptr) {
        return;
    }
    const Row* row = FindRow(window);
    const int steps = row != nullptr ? static_cast<int>(row - rows_.data()) - dragStartIndex_ : 0;
    dragged_ = nullptr;

    if (commit && steps != 0 && !MovePinnedWindow(window, steps)) {
        MessageBeep(MB_ICONWARNING);
    }
    Refresh(); // Also puts the row back if the move was cancelled or refused.
    StartAnimation();
    Layout();
}

void ManageWindow::OnMouseMove(float x, float y)
{
    mouseX_ = x;
    mouseY_ = y;
    if (!trackingMouse_) {
        TRACKMOUSEEVENT track = {sizeof(track), TME_LEAVE, hwnd_, 0};
        trackingMouse_ = TrackMouseEvent(&track) != FALSE;
    }
    if (dragged_ != nullptr) {
        UpdateDrag();
        return;
    }
    const int hover = ElementAt(x, y);
    if (hover != hover_) {
        hover_ = hover;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void ManageWindow::OnMouseDown(float x, float y)
{
    mouseX_ = x;
    mouseY_ = y;
    showFocus_ = false;
    int index = ElementAt(x, y);

    // A pinned row can be dragged by any part that isn't a button.
    const Row* row = nullptr;
    if (y < ViewportHeight() && (index < 0 || elements_[index].kind == ElementKind::Grip)) {
        const auto hit = std::find_if(rows_.begin(), rows_.end(), [&](const Row& r) {
            const float top = r.y - scroll_;
            return r.pinned && Contains({kMargin, top, ClientSize().width - kMargin, top + kRowHeight}, x, y);
        });
        if (hit != rows_.end()) {
            row = &*hit;
            index = static_cast<int>(
                std::find_if(
                    elements_.begin(),
                    elements_.end(),
                    [row](const Element& e) { return e.kind == ElementKind::Grip && e.window == row->window; }) -
                elements_.begin());
        }
    }
    if (index < 0) {
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    SetFocusIndex(index, false);
    if (row != nullptr) {
        dragged_ = row->window;
        dragStartIndex_ = static_cast<int>(row - rows_.data());
        dragOffset_ = y + scroll_ - row->y;
        StartAnimation();
    } else {
        pressing_ = true;
        pressed_ = elements_[index];
    }
    SetCapture(hwnd_);
}

void ManageWindow::OnMouseUp(float x, float y)
{
    if (dragged_ != nullptr) {
        EndDrag(true);
    } else if (pressing_) {
        pressing_ = false;
        const int index = ElementAt(x, y);
        if (index >= 0 && SameElement(elements_[index], pressed_)) {
            Invoke(pressed_);
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    if (GetCapture() == hwnd_) {
        ReleaseCapture();
    }
}

bool ManageWindow::OnKeyDown(WPARAM key)
{
    if (dragged_ != nullptr) {
        if (key == VK_ESCAPE) {
            EndDrag(false);
            ReleaseCapture();
        }
        return true;
    }

    const int count = static_cast<int>(elements_.size());
    const auto moveFocus = [this, count](int step) {
        SetFocusIndex((lastFocusIndex_ + step + count) % count, true);
    };
    switch (key) {
    case VK_ESCAPE:
        DestroyWindow(hwnd_);
        return true; // This object is gone now.
    case VK_TAB:
        showFocus_ = true;
        moveFocus(GetKeyState(VK_SHIFT) < 0 ? -1 : 1);
        return true;
    case VK_UP:
    case VK_DOWN: {
        const int step = key == VK_UP ? -1 : 1;
        showFocus_ = true;
        if (focus_.kind == ElementKind::Grip) {
            MoveFocusedRow(step);
        } else {
            moveFocus(step);
        }
        return true;
    }
    case VK_LEFT:
    case VK_RIGHT:
        showFocus_ = true;
        moveFocus(key == VK_LEFT ? -1 : 1);
        return true;
    case VK_SPACE:
    case VK_RETURN:
        showFocus_ = true;
        Invoke(focus_);
        return true;
    default:
        return false;
    }
}

LRESULT ManageWindow::HandleMessage(UINT message, WPARAM wParam, LPARAM lParam)
{
    const float scale = Scale();
    const float x = GET_X_LPARAM(lParam) / scale;
    const float y = GET_Y_LPARAM(lParam) / scale;

    switch (message) {
    case WM_PAINT:
        Paint();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_SIZE:
        Layout();
        return 0;
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
        RECT rect = {0, 0, std::lround(kMinWidth * scale), std::lround(kMinHeight * scale)};
        AdjustWindowRectExForDpi(
            &rect,
            static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE)),
            FALSE,
            static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_EXSTYLE)),
            GetDpiForWindow(hwnd_));
        info->ptMinTrackSize = {rect.right - rect.left, rect.bottom - rect.top};
        return 0;
    }
    case WM_DPICHANGED: {
        const auto* rect = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(
            hwnd_,
            nullptr,
            rect->left,
            rect->top,
            rect->right - rect->left,
            rect->bottom - rect->top,
            SWP_NOZORDER | SWP_NOACTIVATE);
        for (Row& row : rows_) {
            LoadAppDetails(row, static_cast<int>(std::ceil(kIconSize * Scale())));
        }
        Layout();
        return 0;
    }
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case WM_THEMECHANGED:
    case WM_DWMCOLORIZATIONCOLORCHANGED:
        UpdateTheme();
        break;
    case WM_TIMER:
        if (wParam == kRefreshTimerId) {
            Refresh();
        } else if (wParam == kAnimationTimerId) {
            Animate();
        }
        return 0;
    case WM_MOUSEMOVE:
        OnMouseMove(x, y);
        return 0;
    case WM_MOUSELEAVE:
        trackingMouse_ = false;
        hover_ = -1;
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN:
        OnMouseDown(x, y);
        return 0;
    case WM_LBUTTONUP:
        OnMouseUp(x, y);
        return 0;
    case WM_CAPTURECHANGED:
        pressing_ = false;
        EndDrag(false);
        return 0;
    case WM_MOUSEWHEEL:
        if (dragged_ == nullptr) {
            ScrollTo(scroll_ - GET_WHEEL_DELTA_WPARAM(wParam) * kRowStep / WHEEL_DELTA);
        }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT &&
            (dragged_ != nullptr || (hover_ >= 0 && elements_[hover_].kind == ElementKind::Grip))) {
            SetCursor(LoadCursorW(nullptr, IDC_SIZENS));
            return TRUE;
        }
        break;
    case WM_KEYDOWN:
        if (OnKeyDown(wParam)) {
            return 0;
        }
        break;
    case WM_SETFOCUS:
        NotifyWinEvent(EVENT_OBJECT_FOCUS, hwnd_, OBJID_CLIENT, lastFocusIndex_ + 1);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_KILLFOCUS:
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_GETOBJECT:
        if (static_cast<LONG>(lParam) == OBJID_CLIENT) {
            auto* accessible = new ManageAccessible();
            const LRESULT result =
                LresultFromObject(IID_IAccessible, wParam, static_cast<IAccessible*>(accessible));
            accessible->Release();
            return result;
        }
        break;
    default:
        break;
    }
    return DefWindowProcW(hwnd_, message, wParam, lParam);
}

void ManageWindow::ReleaseSurface()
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
void ManageWindow::Paint()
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

void ManageWindow::FillRounded(const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color)
{
    brush_->SetColor(color);
    target_->FillRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), brush_.Get());
}

void ManageWindow::StrokeRounded(const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color, float width)
{
    const float inset = width / 2;
    brush_->SetColor(color);
    target_->DrawRoundedRectangle(
        D2D1::RoundedRect(
            {rect.left + inset, rect.top + inset, rect.right - inset, rect.bottom - inset}, radius, radius),
        brush_.Get(),
        width);
}

void ManageWindow::DrawString(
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

void ManageWindow::DrawButton(const Element& element, const wchar_t* glyph, const wchar_t* label)
{
    const bool primary = element.kind == ElementKind::RestoreAll;
    const bool enabled = IsEnabled(element);
    const bool hover = hover_ >= 0 && SameElement(elements_[hover_], element) && dragged_ == nullptr;
    const bool pressed = pressing_ && SameElement(pressed_, element) && hover;
    const D2D1_RECT_F& rect = element.rect;

    D2D1_COLOR_F text = palette_.text;
    if (primary && enabled) {
        D2D1_COLOR_F fill = palette_.accent;
        fill.a = pressed ? 0.8f : hover ? 0.9f : 1.0f;
        FillRounded(rect, 4, fill);
        text = palette_.accentText;
    } else {
        FillRounded(
            rect,
            4,
            !enabled        ? palette_.buttonPressed
                : pressed   ? palette_.buttonPressed
                : hover     ? palette_.buttonHover
                            : palette_.button);
        StrokeRounded(rect, 4, palette_.buttonBorder);
        if (!enabled) {
            text = palette_.disabledText;
        } else if (pressed) {
            text = palette_.secondaryText;
        }
    }

    if (glyph != nullptr) {
        DrawString(glyph, glyphFormat_.Get(), {rect.left + 8, rect.top, rect.left + 28, rect.bottom}, text);
        DrawString(label, bodyFormat_.Get(), {rect.left + 34, rect.top, rect.right, rect.bottom}, text);
    } else {
        DrawString(label, buttonFormat_.Get(), rect, text);
    }
}

void ManageWindow::DrawRow(const Row& row)
{
    const float right = ClientSize().width - kMargin;
    const float top = row.y - scroll_;
    if (top > ViewportHeight() || top + kRowHeight < 0) {
        return;
    }

    const D2D1_RECT_F card = {kMargin, top, right, top + kRowHeight};
    const bool held = row.window == dragged_;
    if (held) {
        for (float spread = 6; spread > 0; spread -= 1) {
            FillRounded(
                {card.left - spread, card.top - spread + 4, card.right + spread, card.bottom + spread + 4},
                6 + spread,
                Gray(0, 0.05f));
        }
    }
    FillRounded(card, 6, held ? palette_.heldCard : palette_.card);
    StrokeRounded(card, 6, palette_.cardBorder);

    float left = card.left + 16;
    if (row.pinned) {
        brush_->SetColor(palette_.secondaryText);
        for (const float dotX : {card.left + 17, card.left + 23}) {
            for (const float dotY : {-5.0f, 0.0f, 5.0f}) {
                target_->FillEllipse(
                    D2D1::Ellipse({dotX, top + kRowHeight / 2 + dotY}, 1.3f, 1.3f), brush_.Get());
            }
        }
        left = card.left + 42;
    }

    if (row.icon != nullptr) {
        ComPtr<ID2D1Bitmap> bitmap;
        const float iconTop = top + (kRowHeight - kIconSize) / 2;
        if (SUCCEEDED(target_->CreateBitmap(
                {row.icon->width, row.icon->height},
                row.icon->pixels.data(),
                row.icon->width * 4,
                D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                &bitmap))) {
            target_->DrawBitmap(
                bitmap.Get(), D2D1_RECT_F{left, iconTop, left + kIconSize, iconTop + kIconSize}, row.hidden ? 0.6f : 1.0f);
        }
    }

    float textRight = card.right - 12;
    for (const Element& element : elements_) {
        if (element.window != row.window || element.kind == ElementKind::Grip) {
            continue;
        }
        const bool show = element.kind == ElementKind::Show;
        DrawButton(element, show ? kShowGlyph : kUnpinGlyph, show ? L"Show" : L"Unpin");
        textRight = std::min(textRight, element.rect.left - 12);
    }

    const float textLeft = left + kIconSize + 12;
    std::wstring detail = row.app;
    if (row.hidden) {
        detail += detail.empty() ? L"" : L" \x00B7 ";
        detail += row.inTray ? L"Hidden in tray" : L"Hidden";
    }
    DrawString(
        row.title.empty() ? L"(no title)" : row.title,
        bodyFormat_.Get(),
        {textLeft, top + 11, textRight, top + 31},
        palette_.text);
    DrawString(detail, captionFormat_.Get(), {textLeft, top + 31, textRight, top + 47}, palette_.secondaryText);
}

void ManageWindow::Draw(D2D1_SIZE_F size)
{
    const float viewport = size.height - kFooterHeight;
    const float right = size.width - kMargin;
    target_->Clear(backdrop_ ? Gray(0, 0) : palette_.background);

    target_->PushAxisAlignedClip({0, 0, size.width, viewport}, D2D1_ANTIALIAS_MODE_ALIASED);
    const float top = 8 - scroll_;
    DrawString(L"Always on top", titleFormat_.Get(), {kMargin, top, kMargin + 180, top + 28}, palette_.text);
    if (PinnedCount() > 1) {
        DrawString(
            L"Drag to choose what sits in front",
            captionRightFormat_.Get(),
            {kMargin + 180, top + 4, right, top + 28},
            palette_.secondaryText);
    }

    if (PinnedCount() == 0) {
        const D2D1_RECT_F card = {kMargin, kPinnedTop - scroll_, right, kPinnedTop - scroll_ + kEmptyHeight};
        FillRounded(card, 6, palette_.card);
        StrokeRounded(card, 6, palette_.cardBorder);
        DrawString(
            L"Nothing is pinned. Right-click a title bar to pin a window.",
            bodyFormat_.Get(),
            {card.left + 16, card.top, card.right - 16, card.bottom},
            palette_.secondaryText);
    }
    if (PinnedCount() < static_cast<int>(rows_.size())) {
        const float headingTop = HiddenTop() - 28 - scroll_;
        DrawString(L"Hidden", headingFormat_.Get(), {kMargin, headingTop, right, headingTop + 20}, palette_.text);
    }

    for (const Row& row : rows_) {
        if (row.window != dragged_) {
            DrawRow(row);
        }
    }
    if (const Row* held = FindRow(dragged_)) {
        DrawRow(*held);
    }

    const float content = ContentHeight();
    if (content > viewport) {
        const float track = viewport - 8;
        const float length = std::max(24.0f, track * viewport / content);
        const float offset = (track - length) * scroll_ / (content - viewport);
        FillRounded(
            {size.width - 8, 4 + offset, size.width - 5, 4 + offset + length}, 1.5f, palette_.secondaryText);
    }

    const auto drawFocus = [this](const Element& element) {
        const D2D1_RECT_F& rect = element.rect;
        StrokeRounded({rect.left - 3, rect.top - 3, rect.right + 3, rect.bottom + 3}, 6, palette_.text, 2);
    };
    const bool focusVisible = showFocus_ && GetFocus() == hwnd_ && dragged_ == nullptr;
    const Element& focused = elements_[lastFocusIndex_];
    if (focusVisible && focused.kind != ElementKind::RestoreAll) {
        drawFocus(focused);
    }
    target_->PopAxisAlignedClip();

    brush_->SetColor(palette_.footer);
    target_->FillRectangle({0, viewport, size.width, size.height}, brush_.Get());
    brush_->SetColor(palette_.cardBorder);
    target_->FillRectangle({0, viewport, size.width, viewport + 1}, brush_.Get());
    DrawButton(elements_.back(), nullptr, L"Restore all");
    if (focusVisible && focused.kind == ElementKind::RestoreAll) {
        drawFocus(focused);
    }
}

LRESULT CALLBACK ManageWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (g_manage == nullptr || g_manage->Handle() != hwnd) {
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    if (message == WM_NCDESTROY) {
        g_manage.reset();
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    return g_manage->HandleMessage(message, wParam, lParam);
}

} // namespace

void ShowManageWindow(HINSTANCE instance, HWND owner)
{
    if (g_manage != nullptr) {
        SetForegroundWindow(g_manage->Handle());
        return;
    }

    WNDCLASSEXW windowClass = {};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = ManageWindowProc;
    windowClass.hInstance = instance;
    windowClass.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP_ICON));
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.lpszClassName = kClassName;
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

    // A popup so that its owner counts as its parent, which keeps it out of its
    // own list.
    constexpr DWORD kStyle = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME;
    constexpr DWORD kExStyle = WS_EX_TOPMOST;
    const float scale = dpiX / 96.0f;
    RECT rect = {0, 0, std::lround(kInitialWidth * scale), std::lround(kInitialHeight * scale)};
    AdjustWindowRectExForDpi(&rect, kStyle, FALSE, kExStyle, dpiX);
    const RECT& work = monitorInfo.rcWork;
    const int width = std::min(rect.right - rect.left, work.right - work.left);
    const int height = std::min(rect.bottom - rect.top, work.bottom - work.top);

    HWND hwnd = CreateWindowExW(
        kExStyle,
        kClassName,
        L"Manage Windows",
        kStyle,
        work.left + (work.right - work.left - width) / 2,
        work.top + (work.bottom - work.top - height) / 2,
        width,
        height,
        owner,
        nullptr,
        instance,
        nullptr);
    if (hwnd == nullptr) {
        return;
    }

    g_manage = std::make_unique<ManageWindow>(hwnd, owner);
    if (!g_manage->Initialize()) {
        DestroyWindow(hwnd);
        return;
    }
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
}
