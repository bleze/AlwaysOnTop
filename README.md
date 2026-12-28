<img src="docs/icon.png" alt="" width="96">

# AlwaysOnTop

A lightweight Windows tray utility that adds **Always on Top** and **Hide Window** to every window's system menu.

Right-click a window title bar (or its taskbar button, or press Alt+Space) and toggle **Always on Top** with a checkmark showing the current state, or choose **Hide Window** to make it fully invisible. Hidden windows have no title bar to right-click, so they can only be restored from the tray icon's **Manage Windows** dialog.

## Screenshots

**Manage Windows** shows everything you've pinned or hidden. Drag a pinned window to choose what sits in front.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/manage-dark.png">
  <img src="docs/manage-light.png" alt="The Manage Windows window, listing pinned windows with Unpin buttons and hidden windows with Show buttons" width="538">
</picture>

The tray menu:

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/menu-dark.png">
  <img src="docs/menu-light.png" alt="The tray menu: Manage Windows, Restart as Administrator, Check for Updates, About AlwaysOnTop and Quit" width="210">
</picture>

Both follow the Windows light/dark setting.

## How it works

- `AlwaysOnTop.exe` runs in the notification area and loads `AlwaysOnTopHook.dll`.
- The hook DLL installs global `WH_SHELL`, `WH_CALLWNDPROCRET`, `WH_GETMESSAGE`, and `WH_CBT` hooks.
- Windows only loads a hook DLL into apps of the same bitness, so for 32-bit apps `AlwaysOnTop.exe` also starts a small 32-bit helper that installs a 32-bit build of the same DLL. Both files are embedded in the exe, which writes them next to itself.
- When a window's system menu opens, **Always on Top**, **Hide Window**, and **Hide in Tray** items are injected.
- Selecting **Always on Top** toggles `HWND_TOPMOST` via `SetWindowPos`.
- Selecting **Hide Window** calls `ShowWindow(SW_HIDE)` and tags the window so it shows up in the Manage Windows dialog.
- Selecting **Hide in Tray** hides the window the same way but also gives it its own tray icon, using its process's icon and name; left-click it to restore the window, right-click for a menu. Use it for windows you want back quickly, and plain **Hide Window** for ones you just want out of the way.
- The tray icon's **Manage Windows** dialog lists every pinned and/or hidden window (with its state) and can unpin/unhide them, individually or all at once. Pinned windows are listed topmost first; drag one (or focus its handle and press the up/down arrow keys) to change which sits in front.
- The app follows the system light/dark theme setting for its own dialogs and menus, and switches along with it.

## Build

Requirements: Windows 10+, CMake 3.25+, MSVC (Visual Studio 2022/2026).

```powershell
cmake -S . -B build -G "Visual Studio 18 2026" -A x64
cmake --build build --config Release
```

Output:

```
build/Release/AlwaysOnTop.exe
build/Release/AlwaysOnTopHook-<version>.dll
```

Both files must stay in the same directory. The build also needs the 32-bit (x86) C++ tools, which come with Visual Studio's C++ workload, for the embedded 32-bit files.

## Releases

Pushing a tag matching `v*.*.*` (e.g. `v0.1.0`) triggers a GitHub Actions
workflow that builds the Release binaries, packages them into an Inno Setup
installer, and publishes both the installer and a portable zip to a GitHub
Release.

## Usage

1. Run `AlwaysOnTop.exe`.
2. Right-click any window title bar.
3. Choose **Always on Top** to pin it, or **Hide Window** to hide it.
4. Right-click the tray icon and choose **Manage Windows...** to see pinned/hidden windows and restore them.
5. Right-click the tray icon and choose **Quit** to stop the utility.

## Limitations

- Elevated windows (Run as administrator) require AlwaysOnTop to run elevated as well. Use **Restart as Administrator** in the tray menu to relaunch it elevated; hidden windows carry over.
- Task Manager has its own **Settings → Window management → Always on top** option, which can't be kept in sync from outside, so AlwaysOnTop doesn't offer **Always on Top** for Task Manager (Hide Window and Hide in Tray still work). Use that setting instead.
- Some apps that draw their own title bar may not show a standard system menu when you right-click it.
- Global hooks load a DLL into other processes; some security software may flag this behavior.
- Pinned/hidden state isn't persisted anywhere; it lives only as long as the target window itself does. If you quit AlwaysOnTop.exe while a window is hidden, relaunch the app and use Manage Windows to restore it.

## Donate

If AlwaysOnTop saves you time or just makes juggling windows less painful, consider saying thanks or supporting continued development (**Donate** in the tray menu has QR codes):

| Platform | Link | Fee |
|----------|------|-----|
| PayPal | [paypal.me/blezedk](https://paypal.me/blezedk) | ~3% |
| ⚡ Lightning | `bleze@cake.cash` | ~0% |

## License

MIT