#pragma once

#include <windows.h>

// Opens the "Support AlwaysOnTop" window, or brings it forward if it's already
// open: PayPal and (preferred) Lightning side by side, each with a QR code and
// an address to copy. The same as in MediaCurator and Paddock.
void ShowDonateWindow(HINSTANCE instance, HWND owner);
