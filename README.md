<img src="docs/icon.png" alt="" width="96">

# AlwaysOnTop

A lightweight Windows tray utility that keeps any window on top, hides the ones you don't want to see, and brings them back when you need them.

## Install

Download the installer or the portable zip from the [latest release](https://github.com/bleze/AlwaysOnTop/releases/latest). AlwaysOnTop runs in the notification area, and **Check for Updates** in its tray menu gets you new versions.

## Features

### In every window's menu

Right-click a window's title bar, or press Alt+Space:

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/window-menu-dark.png">
  <img src="docs/window-menu-light.png" alt="A window menu with the added items Always on Top, Hide Window, Hide in Tray and Manage Windows" width="235">
</picture>

- **Always on Top** pins the window above the others. A checkmark shows that it's pinned.
- **Hide Window** makes it fully invisible. Get it back from Manage Windows.
- **Hide in Tray** hides it too, but gives it its own tray icon. Click the icon to get it back.
- **Manage Windows...** opens the window below.

### Manage Windows

Everything pinned, hidden and open in one place. Left-click the tray icon to open it. Drag a pinned window to choose what sits in front.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/manage-dark.png">
  <img src="docs/manage-light.png" alt="The Manage Windows window, listing pinned windows with Unpin buttons, hidden windows with Show buttons and open windows with Pin buttons" width="540">
</picture>

The **⋯** button next to each window has more options:

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/more-dark.png">
  <img src="docs/more-light.png" alt="The more options menu: Always pin this app, Hide with the boss key, and opacity from Solid to 30%" width="278">
</picture>

- **Always pin this app** pins its windows whenever they open.
- **Hide with the boss key** chooses the app for the boss key.
- **Opacity** makes a pinned window see-through until you unpin it.

### Keyboard shortcuts and settings

| Shortcut | Action |
|----------|--------|
| Ctrl+Win+T | Pin or unpin the current window |
| Ctrl+Win+H | Hide the current window in the tray |
| Ctrl+Win+W | Open Manage Windows |
| Ctrl+Win+Z | Boss key: hide the apps you chose, or bring them back |

Change them or turn them off in **Settings** in the tray menu. That's also where you turn the outline around pinned windows on or off. It uses your accent color and needs Windows 11.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/settings-dark.png">
  <img src="docs/settings-light.png" alt="The Settings window, with a button for each keyboard shortcut and a switch for outlining pinned windows" width="540">
</picture>

### Tray menu

Right-click the tray icon:

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/menu-dark.png">
  <img src="docs/menu-light.png" alt="The tray menu: Manage Windows, Settings, Restart as Administrator, Check for Updates, Donate, About AlwaysOnTop and Quit" width="208">
</picture>

All windows and menus follow the Windows light/dark setting.

## How it works

- `AlwaysOnTop.exe` runs in the notification area and loads `AlwaysOnTopHook.dll`.
- The hook DLL installs global `WH_SHELL`, `WH_CALLWNDPROCRET`, `WH_GETMESSAGE`, and `WH_CBT` hooks.
- Windows only loads a hook DLL into apps of the same bitness, so for 32-bit apps `AlwaysOnTop.exe` also starts a small 32-bit helper that installs a 32-bit build of the same DLL. Both files are embedded in the exe, which writes them next to itself.
- When a window's system menu opens, **Always on Top**, **Hide Window**, **Hide in Tray**, and **Manage Windows** items are injected.
- Selecting **Always on Top** toggles `HWND_TOPMOST` via `SetWindowPos`.
- Selecting **Hide Window** calls `ShowWindow(SW_HIDE)` and tags the window so it shows up in the Manage Windows dialog.
- Selecting **Hide in Tray** hides the window the same way but also gives it its own tray icon, using its process's icon and name; left-click it to restore the window, right-click for a menu. Use it for windows you want back quickly, and plain **Hide Window** for ones you just want out of the way.
- Selecting **Manage Windows** there or in the tray menu opens a window that lists every pinned, hidden and open window (with its state) and can pin, unpin and unhide them, or restore all at once. Pinned windows are listed topmost first; drag one (or focus its handle and press the up/down arrow keys) to change which sits in front.
- Apps set to always be pinned are recognized by their file name (or their app id for Store apps). A window you unpin yourself stays unpinned.
- Settings are stored in the registry under `HKEY_CURRENT_USER\Software\AlwaysOnTop`.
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

## Limitations

- Elevated windows (Run as administrator) require AlwaysOnTop to run elevated as well. Use **Restart as Administrator** in the tray menu to relaunch it elevated; hidden windows carry over.
- Task Manager has its own **Settings → Window management → Always on top** option, which can't be kept in sync from outside, so AlwaysOnTop doesn't offer **Always on Top** for Task Manager (Hide Window and Hide in Tray still work). Use that setting instead.
- Some apps that draw their own title bar may not show a standard system menu when you right-click it. Use the keyboard shortcuts or Manage Windows for those.
- Global hooks load a DLL into other processes; some security software may flag this behavior.
- Except for apps you chose to always pin, pinned/hidden state isn't persisted anywhere; it lives only as long as the target window itself does. If you quit AlwaysOnTop.exe while a window is hidden, relaunch the app and use Manage Windows to restore it.

## Donate

If AlwaysOnTop saves you time or just makes juggling windows less painful, consider saying thanks or supporting continued development (**Donate** in the tray menu has QR codes):

| Platform | Link | Fee |
|----------|------|-----|
| PayPal | [paypal.me/blezedk](https://paypal.me/blezedk) | ~3% |
| ⚡ Lightning | `bleze@cake.cash` | ~0% |

## License

MIT