# TaskbarMono

Renders the Windows 11 taskbar application icons in grayscale (black and white)
without modifying any system file and without injecting code into Explorer.

## Overview

TaskbarMono lays an invisible, click-through, per-pixel-alpha window over each
taskbar. Every frame it re-renders the taskbar with `PrintWindow`, converts the
application-button band to grayscale, and composites the result over the live
taskbar. The notification area (clock, network, volume) is left transparent so
it keeps its native colors.

Nothing on disk is changed. The effect exists only while the program is running.

## How it works

1. Enumerate the taskbar windows (`Shell_TrayWnd`, `Shell_SecondaryTrayWnd`).
2. Create one layered overlay window per taskbar.
3. Each frame, capture the taskbar with `PrintWindow(..., PW_RENDERFULLCONTENT)`.
4. Determine the application-button band using UI Automation button geometry
   (locale independent: it uses positions, not button names).
5. Desaturate the band using luma `(R*77 + G*150 + B*29) >> 8`; set every other
   pixel fully transparent.
6. Composite with `UpdateLayeredWindow` using per-pixel alpha.

The refresh rate is adaptive: about 60 Hz while the cursor is over the taskbar,
and about 4 Hz otherwise. The overlay is hidden automatically when a fullscreen
application is active.

## Requirements

- Windows 11 (Windows 10 also supported)
- MinGW-w64 `g++` with C++17 support

## Build

```
powershell -ExecutionPolicy Bypass -File build.ps1
```

The output is `TaskbarMono.exe` in the project root.

## Usage

Run `TaskbarMono.exe`. A tray icon appears.

Left-click double-click on the tray icon, or use the right-click menu:

- Enabled
- Grayscale: app icons
- Grayscale: whole taskbar
- Exit

Keyboard shortcut:

- `Ctrl+Alt+G` toggles the effect on and off.

Diagnostic snapshot (writes one rendered frame to a PNG and exits):

```
TaskbarMono.exe --snapshot frame.png
```

## Notes

- A single instance runs at a time.
- Multiple monitors are supported (one overlay per taskbar).
- Application may take effect at any time; no restart of Explorer is required.

## License

MIT
