#define NOMINMAX

#include "ManageWindow.h"

#include "AlwaysOnTop/Shared.h"
#include "DrawnWindow.h"
#include "ManagedWindows.h"

#include <windowsx.h>

#include <initguid.h>

#include <d2d1.h>
#include <oleacc.h>
#include <propkey.h>
#include <propsys.h>
#include <shellapi.h>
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
constexpr float kPinnedTop = 44;
constexpr float kRowHeight = 60;
constexpr float kRowStep = 64;
constexpr float kEmptyHeight = 60;
constexpr float kButtonWidth = 86;
constexpr float kIconSize = 28;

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

class ManageWindow final : public DrawnWindow {
public:
    ManageWindow(HWND hwnd, HWND owner) : DrawnWindow(hwnd), owner_(owner) {}

    [[nodiscard]] bool Initialize();
    LRESULT HandleMessage(UINT message, WPARAM wParam, LPARAM lParam);

    [[nodiscard]] int ControlCount() const override { return static_cast<int>(elements_.size()); }
    [[nodiscard]] std::wstring ControlName(int index) const override { return ElementName(elements_[index]); }
    [[nodiscard]] D2D1_RECT_F ControlRect(int index) const override { return elements_[index].rect; }
    [[nodiscard]] int ControlAt(float x, float y) const override;
    [[nodiscard]] bool IsControlEnabled(int index) const override { return IsEnabled(elements_[index]); }
    [[nodiscard]] bool IsControlOnScreen(int index) const override
    {
        const Element& element = elements_[index];
        return element.kind == ElementKind::RestoreAll ||
            (element.rect.bottom > 0 && element.rect.top < ViewportHeight());
    }
    [[nodiscard]] bool CanPressControl(int index) const override
    {
        return elements_[index].kind != ElementKind::Grip;
    }
    void PressControl(int index) override { Invoke(elements_[index]); }
    [[nodiscard]] int FocusIndex() const override;
    void SetFocusIndex(int index, bool reveal) override;

private:
    [[nodiscard]] std::wstring ElementName(const Element& element) const;
    [[nodiscard]] bool IsEnabled(const Element& element) const
    {
        return element.kind != ElementKind::RestoreAll || !rows_.empty();
    }
    void Invoke(Element element);
    [[nodiscard]] float ViewportHeight() const { return ClientSize().height - kFooterHeight; }
    [[nodiscard]] int PinnedCount() const;
    [[nodiscard]] float HiddenTop() const;
    [[nodiscard]] float ContentHeight() const;
    [[nodiscard]] float TargetY(size_t index) const;
    [[nodiscard]] Row* FindRow(HWND window);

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

    void Draw(D2D1_SIZE_F size) override;
    void DrawRow(const Row& row);
    void DrawElement(const Element& element, const wchar_t* glyph, const wchar_t* label);

    HWND owner_;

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
};

std::unique_ptr<ManageWindow> g_manage;

bool ManageWindow::Initialize()
{
    if (!InitializeDrawing()) {
        return false;
    }
    Refresh();
    if (!elements_.empty()) {
        focus_ = elements_.front();
    }
    SetTimer(hwnd_, kRefreshTimerId, kRefreshIntervalMs, nullptr);
    return true;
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
    hover_ = trackingMouse_ ? ControlAt(mouseX_, mouseY_) : -1;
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

int ManageWindow::ControlAt(float x, float y) const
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
    const int hover = ControlAt(x, y);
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
    int index = ControlAt(x, y);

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
        const int index = ControlAt(x, y);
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
            return GetAccessibleObject(wParam);
        }
        break;
    default:
        break;
    }
    return DefWindowProcW(hwnd_, message, wParam, lParam);
}

void ManageWindow::DrawElement(const Element& element, const wchar_t* glyph, const wchar_t* label)
{
    ButtonState state;
    state.primary = element.kind == ElementKind::RestoreAll;
    state.enabled = IsEnabled(element);
    state.hover = hover_ >= 0 && SameElement(elements_[hover_], element) && dragged_ == nullptr;
    state.pressed = pressing_ && SameElement(pressed_, element) && state.hover;
    DrawButton(element.rect, glyph, label, state);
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
        DrawElement(element, show ? kShowGlyph : kUnpinGlyph, show ? L"Show" : L"Unpin");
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

    const bool focusVisible = showFocus_ && GetFocus() == hwnd_ && dragged_ == nullptr;
    const Element& focused = elements_[lastFocusIndex_];
    if (focusVisible && focused.kind != ElementKind::RestoreAll) {
        DrawFocus(focused.rect);
    }
    target_->PopAxisAlignedClip();

    DrawFooter(size);
    DrawElement(elements_.back(), nullptr, L"Restore all");
    if (focusVisible && focused.kind == ElementKind::RestoreAll) {
        DrawFocus(focused.rect);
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

    HWND hwnd = CreateCenteredWindow(
        instance, owner, kClassName, ManageWindowProc, L"Manage Windows",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME, kInitialWidth, kInitialHeight);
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
