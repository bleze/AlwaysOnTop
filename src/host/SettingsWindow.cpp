#define NOMINMAX

#include "SettingsWindow.h"

#include "AlwaysOnTop/Shared.h"
#include "DrawnWindow.h"
#include "Hotkeys.h"
#include "Settings.h"
#include "Theme.h"

#include <memory>
#include <string>

namespace {

constexpr wchar_t kClassName[] = L"AlwaysOnTopSettingsWindow";

// Everything below is in device-independent pixels.
constexpr float kWidth = 540;
constexpr float kMargin = DrawnWindow::kMargin;
constexpr float kListTop = 44;
constexpr float kRowHeight = 60;
constexpr float kRowStep = 64;
constexpr float kHotkeyWidth = 150;
constexpr float kSwitchWidth = 40;
constexpr float kSwitchHeight = 20;

struct RowText {
    const wchar_t* title;
    const wchar_t* detail;
};

// The hotkeys in the order of HotkeyAction, then the outline switch.
constexpr RowText kRows[] = {
    {L"Pin or unpin the current window", L"Same as Always on Top in its menu"},
    {L"Hide the current window in the tray", L"Click its tray icon to get it back"},
    {L"Open Manage Windows", L"Everything pinned, hidden and open"},
    {L"Boss key", L"Hides apps chosen in Manage Windows"},
    {L"Outline pinned windows", L"A thin border in your accent color"},
};
constexpr int kOutlineRow = kHotkeyCount;

// Windows 10 has no colored window borders.
[[nodiscard]] int RowCount()
{
    static const bool hasBorders = GetWindowsBuild() >= 22000;
    return hasBorders ? kOutlineRow + 1 : kOutlineRow;
}

[[nodiscard]] float WindowHeight()
{
    return kListTop + RowCount() * kRowStep + 12 + DrawnWindow::kFooterHeight;
}

class SettingsWindow final : public ButtonWindow {
public:
    SettingsWindow(HWND hwnd, HWND owner) : ButtonWindow(hwnd), owner_(owner) { focus_ = RowCount(); }

    [[nodiscard]] bool Initialize() { return InitializeDrawing(); }

    // One control for each row, and the Close button.
    [[nodiscard]] int ControlCount() const override { return RowCount() + 1; }
    [[nodiscard]] std::wstring ControlName(int index) const override;
    [[nodiscard]] D2D1_RECT_F ControlRect(int index) const override;
    void PressControl(int index) override;

private:
    bool OnKeyDown(WPARAM key, LPARAM lParam) override;
    void OnFocusLost() override { EndCapture(); }
    void Draw(D2D1_SIZE_F size) override;
    void EndCapture();
    [[nodiscard]] std::wstring HotkeyLabel(int index) const;

    HWND owner_;
    int capturing_ = -1; // The hotkey that's being changed.
};

std::unique_ptr<SettingsWindow> g_settings;

std::wstring SettingsWindow::HotkeyLabel(int index) const
{
    if (index == capturing_) {
        return L"Press keys\x2026";
    }
    const std::wstring text = FormatHotkey(GetSettings().hotkeys[index]);
    return text.empty() ? L"Off" : text;
}

std::wstring SettingsWindow::ControlName(int index) const
{
    if (index == RowCount()) {
        return L"Close";
    }
    const std::wstring title = kRows[index].title;
    if (index == kOutlineRow) {
        return title + (GetSettings().outlinePinned ? L", on" : L", off");
    }
    return title + L", " + HotkeyLabel(index) +
        (IsHotkeyTaken(static_cast<HotkeyAction>(index)) ? L", used by another app" : L"");
}

D2D1_RECT_F SettingsWindow::ControlRect(int index) const
{
    if (index == RowCount()) {
        const float top = WindowHeight() - (kFooterHeight + kButtonHeight) / 2;
        return {kWidth - kMargin - 112, top, kWidth - kMargin, top + kButtonHeight};
    }
    const float middle = kListTop + index * kRowStep + kRowHeight / 2;
    const float right = kWidth - kMargin - 12;
    const float width = index == kOutlineRow ? kSwitchWidth : kHotkeyWidth;
    const float height = index == kOutlineRow ? kSwitchHeight : kButtonHeight;
    return {right - width, middle - height / 2, right, middle + height / 2};
}

void SettingsWindow::EndCapture()
{
    if (capturing_ >= 0) {
        capturing_ = -1;
        RegisterHotkeys(owner_);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void SettingsWindow::PressControl(int index)
{
    const bool wasCapturing = index == capturing_;
    EndCapture();
    if (index == RowCount()) {
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    } else if (index == kOutlineRow) {
        GetSettings().outlinePinned = !GetSettings().outlinePinned;
        SaveSettings();
        PostMessageW(owner_, RegisterWindowMessageW(kHiddenStateChangedMessageName), 0, 0);
    } else if (!wasCapturing) {
        capturing_ = index;
        UnregisterHotkeys(owner_); // So that they can be pressed here.
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

bool SettingsWindow::OnKeyDown(WPARAM key, LPARAM lParam)
{
    if (capturing_ < 0) {
        return ButtonWindow::OnKeyDown(key, lParam);
    }

    const auto isDown = [](int virtualKey) { return GetKeyState(virtualKey) < 0; };
    const UINT modifiers = (isDown(VK_CONTROL) ? MOD_CONTROL : 0) | (isDown(VK_MENU) ? MOD_ALT : 0) |
        (isDown(VK_SHIFT) ? MOD_SHIFT : 0) | (isDown(VK_LWIN) || isDown(VK_RWIN) ? MOD_WIN : 0);
    const bool repeated = (lParam & (1 << 30)) != 0;
    switch (key) {
    case VK_CONTROL:
    case VK_MENU:
    case VK_SHIFT:
    case VK_LWIN:
    case VK_RWIN:
    case VK_CAPITAL:
    case VK_NUMLOCK:
        return true;
    default:
        break;
    }
    if (repeated) {
        return true; // Such as the Enter key that got us here.
    }
    if (modifiers == 0 && key == VK_ESCAPE) {
        EndCapture();
        return true;
    }

    DWORD hotkey = 0;
    if (modifiers != 0 || (key != VK_BACK && key != VK_DELETE)) {
        // Anything less would take a key away from normal typing.
        const bool functionKey = key >= VK_F1 && key <= VK_F24;
        if (!functionKey && (modifiers & (MOD_CONTROL | MOD_ALT | MOD_WIN)) == 0) {
            MessageBeep(MB_ICONWARNING);
            return true;
        }
        hotkey = static_cast<DWORD>(MAKELONG(key, modifiers));
    }
    Settings& settings = GetSettings();
    for (DWORD& other : settings.hotkeys) {
        if (other == hotkey) {
            other = 0;
        }
    }
    settings.hotkeys[capturing_] = hotkey;
    SaveSettings();
    EndCapture();
    return true;
}

void SettingsWindow::Draw(D2D1_SIZE_F size)
{
    target_->Clear(backdrop_ ? Gray(0, 0) : palette_.background);
    DrawString(L"Settings", titleFormat_.Get(), {kMargin, 8, size.width - kMargin, 36}, palette_.text);

    for (int i = 0; i < RowCount(); ++i) {
        const float top = kListTop + i * kRowStep;
        const D2D1_RECT_F card = {kMargin, top, size.width - kMargin, top + kRowHeight};
        const D2D1_RECT_F control = ControlRect(i);
        FillRounded(card, 6, palette_.card);
        StrokeRounded(card, 6, palette_.cardBorder);

        const wchar_t* detail = kRows[i].detail;
        if (i == capturing_) {
            detail = L"Backspace turns it off, Esc cancels";
        } else if (i < kHotkeyCount && IsHotkeyTaken(static_cast<HotkeyAction>(i))) {
            detail = L"Doesn't work, as another app uses these keys";
        }
        const float textLeft = card.left + 16;
        const float textRight = control.left - 12;
        DrawString(kRows[i].title, bodyFormat_.Get(), {textLeft, top + 11, textRight, top + 31}, palette_.text);
        DrawString(detail, captionFormat_.Get(), {textLeft, top + 31, textRight, top + 47}, palette_.secondaryText);

        const ButtonState state = StateOf(i);
        if (i != kOutlineRow) {
            DrawButton(control, nullptr, HotkeyLabel(i).c_str(), state);
            continue;
        }
        const bool on = GetSettings().outlinePinned;
        if (on) {
            FillRounded(control, kSwitchHeight / 2, palette_.accent);
        } else {
            FillRounded(control, kSwitchHeight / 2, state.hover ? palette_.buttonHover : palette_.button);
            StrokeRounded(control, kSwitchHeight / 2, palette_.secondaryText);
        }
        const float radius = state.hover ? 7.0f : 6.0f;
        const float x = on ? control.right - kSwitchHeight / 2 : control.left + kSwitchHeight / 2;
        brush_->SetColor(on ? palette_.accentText : palette_.secondaryText);
        target_->FillEllipse(D2D1::Ellipse({x, (control.top + control.bottom) / 2}, radius, radius), brush_.Get());
    }

    DrawFooter(size);
    ButtonState close = StateOf(RowCount());
    close.primary = true;
    DrawButton(ControlRect(RowCount()), nullptr, L"Close", close);
    DrawFocusedControl();
}

LRESULT CALLBACK SettingsWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (g_settings == nullptr || g_settings->Handle() != hwnd) {
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    if (message == WM_NCDESTROY) {
        g_settings.reset();
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    return g_settings->HandleMessage(message, wParam, lParam);
}

} // namespace

void ShowSettingsWindow(HINSTANCE instance, HWND owner)
{
    if (g_settings != nullptr) {
        SetForegroundWindow(g_settings->Handle());
        return;
    }

    HWND hwnd = CreateCenteredWindow(
        instance, owner, kClassName, SettingsWindowProc, L"AlwaysOnTop Settings", WS_POPUP | WS_CAPTION | WS_SYSMENU,
        kWidth, WindowHeight());
    if (hwnd == nullptr) {
        return;
    }

    g_settings = std::make_unique<SettingsWindow>(hwnd, owner);
    if (!g_settings->Initialize()) {
        DestroyWindow(hwnd);
        return;
    }
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
}
