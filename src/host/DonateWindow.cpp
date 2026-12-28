#define NOMINMAX

#include "DonateWindow.h"

#include "DrawnWindow.h"
#include "resource.h"

#include <commctrl.h>
#include <oleacc.h>
#include <shellapi.h>
#include <wincodec.h>
#include <windowsx.h>

#include <cmath>
#include <cstring>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;

constexpr wchar_t kClassName[] = L"AlwaysOnTopDonateWindow";
constexpr wchar_t kPayPalUrl[] = L"https://paypal.me/blezedk";
constexpr wchar_t kPayPalAddress[] = L"paypal.me/blezedk";
constexpr wchar_t kLightningAddress[] = L"bleze@cake.cash";
constexpr UINT_PTR kCopiedTimerId = 1;
constexpr UINT kCopiedMs = 1500;

// Shared by Segoe Fluent Icons (Windows 11) and Segoe MDL2 Assets (Windows 10).
constexpr wchar_t kCopyGlyph[] = L"\xE8C8";
constexpr wchar_t kOpenGlyph[] = L"\xE8A7";
constexpr wchar_t kCopiedGlyph[] = L"\xE73E";

// Everything below is in device-independent pixels.
constexpr float kWidth = 500;
constexpr float kHeight = 436;
constexpr float kMargin = DrawnWindow::kMargin;
constexpr float kCardWidth = 222;
constexpr float kCardTop = 90;
constexpr float kCardBottom = 356;
constexpr float kPayPalLeft = kMargin;
constexpr float kLightningLeft = kWidth - kMargin - kCardWidth;
constexpr float kQrSize = 180;
constexpr float kQrTop = 128;
constexpr float kAddressTop = 318;
constexpr float kAddressHeight = 28;
constexpr float kPadding = 10;
constexpr float kIconButtonWidth = 32;
constexpr float kFooterButtonTop = kHeight - (DrawnWindow::kFooterHeight + DrawnWindow::kButtonHeight) / 2;

enum Control { kCopyPayPal, kOpenPayPal, kCopyLightning, kClose, kControlCount };

struct ControlInfo {
    const wchar_t* name;
    const wchar_t* tooltip;
    D2D1_RECT_F rect;
};

[[nodiscard]] constexpr D2D1_RECT_F IconButtonRect(float right)
{
    return {right - kIconButtonWidth, kAddressTop, right, kAddressTop + kAddressHeight};
}

constexpr float kPayPalRight = kPayPalLeft + kCardWidth - kPadding;
constexpr ControlInfo kControls[kControlCount] = {
    {L"Copy PayPal address", L"Copy to clipboard", IconButtonRect(kPayPalRight - kIconButtonWidth - 4)},
    {L"Open PayPal in browser", L"Open in browser", IconButtonRect(kPayPalRight)},
    {L"Copy Lightning address", L"Copy to clipboard", IconButtonRect(kLightningLeft + kCardWidth - kPadding)},
    {L"Close", nullptr,
     {kWidth - kMargin - 112, kFooterButtonTop, kWidth - kMargin, kFooterButtonTop + DrawnWindow::kButtonHeight}},
};

[[nodiscard]] bool CopyText(HWND hwnd, const wchar_t* text)
{
    if (!OpenClipboard(hwnd)) {
        return false;
    }
    EmptyClipboard();
    bool copied = false;
    const size_t size = (wcslen(text) + 1) * sizeof(wchar_t);
    if (HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, size)) {
        if (void* data = GlobalLock(memory)) {
            memcpy(data, text, size);
            GlobalUnlock(memory);
            copied = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
        }
        if (!copied) {
            GlobalFree(memory);
        }
    }
    CloseClipboard();
    return copied;
}

// Decodes a PNG resource, smoothly scaled to size x size. Premultiplied BGRA,
// or empty if that failed.
[[nodiscard]] std::vector<BYTE> LoadScaledPng(int resourceId, UINT size)
{
    HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(resourceId), RT_RCDATA);
    HGLOBAL loaded = resource != nullptr ? LoadResource(nullptr, resource) : nullptr;
    void* data = loaded != nullptr ? LockResource(loaded) : nullptr;
    if (data == nullptr) {
        return {};
    }

    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICBitmapSource> image;
    std::vector<BYTE> pixels(static_cast<size_t>(size) * size * 4);
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(static_cast<BYTE*>(data), SizeofResource(nullptr, resource))) ||
        FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(factory->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(frame.Get(), size, size, WICBitmapInterpolationModeFant)) ||
        FAILED(WICConvertBitmapSource(GUID_WICPixelFormat32bppPBGRA, scaler.Get(), &image)) ||
        FAILED(image->CopyPixels(nullptr, size * 4, static_cast<UINT>(pixels.size()), pixels.data()))) {
        return {};
    }
    return pixels;
}

class DonateWindow final : public DrawnWindow {
public:
    using DrawnWindow::DrawnWindow;

    [[nodiscard]] bool Initialize();
    LRESULT HandleMessage(UINT message, WPARAM wParam, LPARAM lParam);

    [[nodiscard]] int ControlCount() const override { return kControlCount; }
    [[nodiscard]] std::wstring ControlName(int index) const override { return kControls[index].name; }
    [[nodiscard]] D2D1_RECT_F ControlRect(int index) const override { return kControls[index].rect; }
    [[nodiscard]] int ControlAt(float x, float y) const override;
    void PressControl(int index) override;
    [[nodiscard]] int FocusIndex() const override { return focus_; }
    void SetFocusIndex(int index, bool reveal) override;

private:
    void Copy(int control, const wchar_t* text);
    void LoadQrCodes();
    void UpdateTooltips();
    void SetHover(int hover);
    bool OnKeyDown(WPARAM key);

    void Draw(D2D1_SIZE_F size) override;
    void DrawColumn(float left, const wchar_t* title, const std::vector<BYTE>& qr, const wchar_t* address);

    HWND tooltip_ = nullptr;
    UINT qrPixels_ = 0;
    std::vector<BYTE> payPalQr_;
    std::vector<BYTE> lightningQr_;
    int focus_ = kClose;
    bool showFocus_ = false;
    int hover_ = -1;
    int pressed_ = -1;
    int copied_ = -1; // The copy button that shows a checkmark for now.
    bool trackingMouse_ = false;
};

std::unique_ptr<DonateWindow> g_donate;

bool DonateWindow::Initialize()
{
    if (!InitializeDrawing()) {
        return false;
    }
    LoadQrCodes();
    tooltip_ = CreateWindowExW(
        WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT,
        CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, hwnd_, nullptr, nullptr, nullptr);
    UpdateTooltips();
    return true;
}

void DonateWindow::LoadQrCodes()
{
    qrPixels_ = static_cast<UINT>(std::lround(kQrSize * Scale()));
    payPalQr_ = LoadScaledPng(IDR_PAYPAL_QR, qrPixels_);
    lightningQr_ = LoadScaledPng(IDR_LIGHTNING_QR, qrPixels_);
}

void DonateWindow::UpdateTooltips()
{
    const float scale = Scale();
    for (int i = 0; i < kControlCount; ++i) {
        const ControlInfo& control = kControls[i];
        if (control.tooltip == nullptr) {
            continue;
        }
        TTTOOLINFOW info = {};
        info.cbSize = sizeof(info);
        info.uFlags = TTF_SUBCLASS;
        info.hwnd = hwnd_;
        info.uId = static_cast<UINT_PTR>(i);
        info.rect = {
            std::lround(control.rect.left * scale), std::lround(control.rect.top * scale),
            std::lround(control.rect.right * scale), std::lround(control.rect.bottom * scale)};
        info.lpszText = const_cast<wchar_t*>(control.tooltip);
        SendMessageW(tooltip_, TTM_DELTOOLW, 0, reinterpret_cast<LPARAM>(&info));
        SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&info));
    }
}

int DonateWindow::ControlAt(float x, float y) const
{
    for (int i = 0; i < kControlCount; ++i) {
        if (Contains(kControls[i].rect, x, y)) {
            return i;
        }
    }
    return -1;
}

void DonateWindow::Copy(int control, const wchar_t* text)
{
    if (!CopyText(hwnd_, text)) {
        MessageBeep(MB_ICONWARNING);
        return;
    }
    copied_ = control;
    SetTimer(hwnd_, kCopiedTimerId, kCopiedMs, nullptr);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void DonateWindow::PressControl(int index)
{
    switch (index) {
    case kCopyPayPal:
        Copy(index, kPayPalUrl);
        break;
    case kCopyLightning:
        Copy(index, kLightningAddress);
        break;
    case kOpenPayPal:
        ShellExecuteW(hwnd_, L"open", kPayPalUrl, nullptr, nullptr, SW_SHOWNORMAL);
        // We're topmost, so we'd be in the way of the browser.
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        break;
    case kClose:
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        break;
    default:
        break;
    }
}

void DonateWindow::SetFocusIndex(int index, bool)
{
    focus_ = index;
    NotifyWinEvent(EVENT_OBJECT_FOCUS, hwnd_, OBJID_CLIENT, index + 1);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void DonateWindow::SetHover(int hover)
{
    if (hover != hover_) {
        hover_ = hover;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

bool DonateWindow::OnKeyDown(WPARAM key)
{
    int step = 1;
    switch (key) {
    case VK_ESCAPE:
        PressControl(kClose);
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
    SetFocusIndex((focus_ + step + kControlCount) % kControlCount, true);
    return true;
}

void DonateWindow::DrawColumn(
    float left, const wchar_t* title, const std::vector<BYTE>& qr, const wchar_t* address)
{
    const float right = left + kCardWidth;
    DrawString(title, headingCenterFormat_.Get(), {left, 100, right, 120}, palette_.text);

    ComPtr<ID2D1Bitmap> bitmap;
    if (!qr.empty() &&
        SUCCEEDED(target_->CreateBitmap(
            {qrPixels_, qrPixels_}, qr.data(), qrPixels_ * 4,
            D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
            &bitmap))) {
        // On whole pixels, to keep it sharp.
        const float scale = Scale();
        const float x = std::round((left + (kCardWidth - kQrSize) / 2) * scale) / scale;
        const float y = std::round(kQrTop * scale) / scale;
        const float size = qrPixels_ / scale;
        target_->DrawBitmap(bitmap.Get(), D2D1_RECT_F{x, y, x + size, y + size});
    }

    DrawString(
        address, bodyFormat_.Get(), {left + kPadding, kAddressTop, right, kAddressTop + kAddressHeight},
        palette_.text);
}

void DonateWindow::Draw(D2D1_SIZE_F size)
{
    const D2D1_COLOR_F orange = D2D1::ColorF(0xF7931A);
    target_->Clear(backdrop_ ? Gray(0, 0) : palette_.background);
    DrawString(
        L"If AlwaysOnTop saves you time or just makes juggling windows less painful, consider saying thanks or "
        L"supporting continued development.",
        paragraphFormat_.Get(), {kMargin, 12, size.width - kMargin, 60}, palette_.text);

    const D2D1_RECT_F payPalCard = {kPayPalLeft, kCardTop, kPayPalLeft + kCardWidth, kCardBottom};
    FillRounded(payPalCard, 6, palette_.card);
    StrokeRounded(payPalCard, 6, palette_.cardBorder);
    DrawColumn(kPayPalLeft, L"PayPal", payPalQr_, kPayPalAddress);

    // The badge rests on the card's border.
    const D2D1_RECT_F lightningCard = {kLightningLeft, kCardTop, kLightningLeft + kCardWidth, kCardBottom};
    FillRounded(lightningCard, 6, palette_.card);
    StrokeRounded(lightningCard, 6, orange);
    const float center = kLightningLeft + kCardWidth / 2;
    const D2D1_RECT_F badge = {center - 52, kCardTop - 23, center + 52, kCardTop + 1};
    FillRounded(badge, 4, orange);
    DrawString(L"\x2605  Preferred", headingCenterFormat_.Get(), badge, Gray(1));
    DrawColumn(kLightningLeft, L"\x26A1 Lightning", lightningQr_, kLightningAddress);

    DrawFooter(size);
    for (int i = 0; i < kControlCount; ++i) {
        const wchar_t* glyph = i == kClose ? nullptr
            : i == kOpenPayPal             ? kOpenGlyph
            : i == copied_                 ? kCopiedGlyph
                                           : kCopyGlyph;
        ButtonState state;
        state.primary = i == kClose;
        state.hover = hover_ == i && (pressed_ < 0 || pressed_ == i);
        state.pressed = state.hover && pressed_ == i;
        DrawButton(kControls[i].rect, glyph, i == kClose ? L"Close" : nullptr, state);
    }
    if (showFocus_ && GetFocus() == hwnd_) {
        DrawFocus(kControls[focus_].rect);
    }
}

LRESULT DonateWindow::HandleMessage(UINT message, WPARAM wParam, LPARAM lParam)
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
        LoadQrCodes();
        UpdateTooltips();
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
        if (wParam == kCopiedTimerId) {
            KillTimer(hwnd_, kCopiedTimerId);
            copied_ = -1;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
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
        if (OnKeyDown(wParam)) {
            return 0;
        }
        break;
    case WM_SETFOCUS:
        NotifyWinEvent(EVENT_OBJECT_FOCUS, hwnd_, OBJID_CLIENT, focus_ + 1);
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

LRESULT CALLBACK DonateWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (g_donate == nullptr || g_donate->Handle() != hwnd) {
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    if (message == WM_NCDESTROY) {
        g_donate.reset();
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    return g_donate->HandleMessage(message, wParam, lParam);
}

} // namespace

void ShowDonateWindow(HINSTANCE instance, HWND owner)
{
    if (g_donate != nullptr) {
        SetForegroundWindow(g_donate->Handle());
        return;
    }

    HWND hwnd = CreateCenteredWindow(
        instance, owner, kClassName, DonateWindowProc, L"Support AlwaysOnTop", WS_POPUP | WS_CAPTION | WS_SYSMENU,
        kWidth, kHeight);
    if (hwnd == nullptr) {
        return;
    }

    g_donate = std::make_unique<DonateWindow>(hwnd);
    if (!g_donate->Initialize()) {
        DestroyWindow(hwnd);
        return;
    }
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
}
