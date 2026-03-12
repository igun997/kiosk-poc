# sismed-poc: Flutter Kiosk Mode POC

Proof-of-concept Flutter application that runs in kiosk mode with system hotkey blocking and a secret exit key.

## What it does

- Launches in **fullscreen kiosk mode**
- **Blocks system hotkeys**: Alt+Tab, Alt+F4, Super/Win key, Ctrl+Esc, Alt+Esc
- **Secret exit**: press `C` to disable kiosk mode and close the app
- **Live key event log** on screen showing intercepted keys
- Supports **Linux (X11)** and **Windows (10/11)**

## How it works

### Linux
- `XGrabKeyboard` intercepts keys before the window manager
- `delete-event` handler blocks Alt+F4 window close
- Focus guard (timer + `focus-out-event`) prevents Alt+Tab escape
- `gtk_window_set_keep_above` keeps the window on top

### Windows
- `WH_KEYBOARD_LL` low-level keyboard hook blocks system hotkeys
- `WM_CLOSE` / `WM_SYSCOMMAND` handlers block window close
- Focus guard timer reclaims foreground if another window steals it
- `HWND_TOPMOST` with borderless fullscreen
- Compatible with Windows 10 and Windows 11

### Flutter
- `Focus` widget with `onKeyEvent` listens for `C` key press
- `MethodChannel('com.sismed.kiosk')` communicates with native code
- Methods: `enableKiosk`, `disableKiosk`

## Prerequisites

- [FVM](https://fvm.app/) (Flutter Version Management)
- Flutter SDK (installed via FVM)
- Linux: GTK3 and X11 dev libraries (`libgtk-3-dev`, `libx11-dev`)
- Windows: Visual Studio with C++ desktop development workload

## Setup

```bash
git clone https://github.com/igun997/kiosk-poc.git
cd kiosk-poc
fvm install
```

## Run

```bash
# Linux
fvm flutter run -d linux

# Windows
fvm flutter run -d windows
```

## Build

```bash
# Linux
fvm flutter build linux --release

# Windows
fvm flutter build windows --release
```

## Blocked Hotkeys

| Hotkey | Linux | Windows |
|--------|-------|---------|
| Alt+Tab | Focus guard reclaims | Keyboard hook blocks |
| Alt+F4 | delete-event + key filter | Keyboard hook + WM_CLOSE |
| Super/Win key | XGrabKeyboard | Keyboard hook |
| Ctrl+Esc | Key filter | Keyboard hook |
| Alt+Esc | Key filter | Keyboard hook |
| Ctrl+Shift+Esc | - | Keyboard hook |
| Print Screen | - | Keyboard hook |
| Alt+Space | - | WM_SYSCOMMAND |

## Exit

Press `C` on the keyboard to exit kiosk mode.
