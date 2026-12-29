#pragma once

#include <windows.h>

#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <memory>
#include <string>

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

struct ButtonState {
    bool primary = false;
    bool enabled = true;
    bool hover = false;
    bool pressed = false;
};

[[nodiscard]] D2D1_COLOR_F Gray(float level, float alpha = 1);
[[nodiscard]] bool Contains(const D2D1_RECT_F& rect, float x, float y);

// A window whose whole content we draw ourselves, in the Windows 11 style and
// the system's light or dark theme. Its controls are drawn too, and exposed to
// screen readers through the functions below, by 0-based index. All coordinates
// are in device-independent pixels.
class DrawnWindow {
public:
    static constexpr float kMargin = 20;
    static constexpr float kFooterHeight = 64;
    static constexpr float kButtonHeight = 32;

    explicit DrawnWindow(HWND hwnd) : hwnd_(hwnd) {}
    virtual ~DrawnWindow();

    DrawnWindow(const DrawnWindow&) = delete;
    DrawnWindow& operator=(const DrawnWindow&) = delete;

    [[nodiscard]] HWND Handle() const { return hwnd_; }
    [[nodiscard]] float Scale() const { return GetDpiForWindow(hwnd_) / 96.0f; }

    [[nodiscard]] virtual int ControlCount() const = 0;
    [[nodiscard]] virtual std::wstring ControlName(int index) const = 0;
    [[nodiscard]] virtual D2D1_RECT_F ControlRect(int index) const = 0;
    [[nodiscard]] virtual int ControlAt(float x, float y) const = 0; // -1 if none.
    [[nodiscard]] virtual bool IsControlEnabled(int) const { return true; }
    [[nodiscard]] virtual bool IsControlOnScreen(int) const { return true; }
    [[nodiscard]] virtual bool CanPressControl(int) const { return true; }
    virtual void PressControl(int index) = 0;
    [[nodiscard]] virtual int FocusIndex() const = 0;
    virtual void SetFocusIndex(int index, bool reveal) = 0;

protected:
    [[nodiscard]] bool InitializeDrawing();
    [[nodiscard]] D2D1_SIZE_F ClientSize() const;
    void UpdateTheme();
    [[nodiscard]] LRESULT GetAccessibleObject(WPARAM wParam);

    void Paint();
    virtual void Draw(D2D1_SIZE_F size) = 0;
    void DrawFooter(D2D1_SIZE_F size);
    // The glyph is centered if there's no label. Either may be null.
    void DrawButton(const D2D1_RECT_F& rect, const wchar_t* glyph, const wchar_t* label, const ButtonState& state);
    void DrawFocus(const D2D1_RECT_F& rect);
    void DrawString(
        const std::wstring& text, IDWriteTextFormat* format, const D2D1_RECT_F& rect, const D2D1_COLOR_F& color);
    void FillRounded(const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color);
    void StrokeRounded(const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color, float width = 1);

    HWND hwnd_;
    Palette palette_ = {};
    bool backdrop_ = false;

    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> target_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> titleFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> headingFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> headingCenterFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> bodyFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> paragraphFormat_; // Wraps, unlike the others.
    Microsoft::WRL::ComPtr<IDWriteTextFormat> buttonFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> captionFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> captionRightFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> glyphFormat_;

private:
    void ReleaseSurface();

    // What accessibility objects refer to us by. Screen readers can hold on to
    // those after the window is gone, when this points to null.
    std::shared_ptr<DrawnWindow*> self_ = std::make_shared<DrawnWindow*>(this);

    Microsoft::WRL::ComPtr<ID2D1Factory> d2d_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_;
    HDC surfaceDc_ = nullptr;
    HBITMAP surface_ = nullptr;
    HGDIOBJ oldSurface_ = nullptr;
    SIZE surfaceSize_ = {};
};

// A drawn window with a few buttons in fixed places, and no other input. Its
// size is fixed too.
class ButtonWindow : public DrawnWindow {
public:
    using DrawnWindow::DrawnWindow;

    LRESULT HandleMessage(UINT message, WPARAM wParam, LPARAM lParam);

    [[nodiscard]] int ControlAt(float x, float y) const override;
    [[nodiscard]] int FocusIndex() const override { return focus_; }
    void SetFocusIndex(int index, bool reveal) override;

protected:
    // Returns false for keys it has no use for.
    virtual bool OnKeyDown(WPARAM key, LPARAM lParam);
    virtual void OnScaleChanged() {}
    virtual void OnTimer(WPARAM) {}
    virtual void OnFocusLost() {}
    [[nodiscard]] ButtonState StateOf(int index) const;
    void DrawFocusedControl();

    int focus_ = 0;

private:
    void SetHover(int hover);

    bool showFocus_ = false;
    int hover_ = -1;
    int pressed_ = -1;
    bool trackingMouse_ = false;
};

// Creates a hidden topmost window with the given client size, centered on the
// monitor the user is working on. Use WS_POPUP, so that its owner counts as its
// parent, which keeps it out of the Manage Windows list.
[[nodiscard]] HWND CreateCenteredWindow(
    HINSTANCE instance, HWND owner, const wchar_t* className, WNDPROC proc, const wchar_t* title, DWORD style,
    float width, float height);
