# TidyTiles

A small, portable window-zone manager for Windows 10/11 — a standalone fork of
[PowerToys FancyZones](https://github.com/microsoft/PowerToys/tree/main/src/modules/fancyzones)
(forked from tag `v0.102.3290`).

- **Portable:** no installer, no registry use unless you enable "Start with Windows", no `%LOCALAPPDATA%` use. All data lives in `config\` next to the exe
  (falls back to `%LOCALAPPDATA%\TidyTiles` only if that folder is read-only).
- **Light:** native C++ core, statically linked CRT (no redistributables needed), no telemetry.
- **Side by side with PowerToys:** all mutex/event names are different. Note that both programs register the same
  default editor hotkey (Win+`) and both react to window dragging, so don't run both with zones enabled at once.

> Status: **Phase 2** (tray, settings window, autostart, admin mode, crash restart). Release packaging is Phase 3.

## Layout of a build
```
TidyTiles.exe            tray + native zone engine (~1 MB)
editor\TidyTiles.Editor.exe  + .NET runtime & WPF files (self-contained, ~160 MB)
config\                  created on first run: settings.json, *-layouts.json, Logs\
```

## Building
Requirements (all free):
- Visual Studio 2022 **Build Tools** with *Desktop development with C++* (MSVC v143 + Windows 11 SDK 26100)
- **.NET SDK 10**
- Internet access for the first NuGet restore (C++/WinRT, WIL, ModernWpfUI, System.IO.Abstractions)

```powershell
powershell -ExecutionPolicy Bypass -File tools\build.ps1            # Release x64, core + editor
powershell -ExecutionPolicy Bypass -File tools\build.ps1 -SkipEditor # core only (fast)
```
Output: `out\x64\Release\`. Build errors: `out\build.log`.

## Using it
Run `TidyTiles.exe`; it lives in the tray. Hold **Shift** while dragging a window to snap it into a zone. Press the editor hotkey
(default **Win+`**) or double-click the tray icon to open the layout editor.

Tray menu: *Open layout editor*, *Settings...*, *Start with Windows* (writes one `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` value, the only registry use, and only
when you tick it), *Run as administrator* (restarts elevated after a UAC prompt, needed to snap elevated windows),
*Open config folder*, *Exit*. If the zone engine crashes it is restarted automatically (it stops after 5 crashes in a minute and
the menu then offers *Restart zone engine*).

Note: "Start with Windows" starts TidyTiles normally (not elevated). Autostart as administrator would need a scheduled task and is not implemented.

## License
MIT. Contains code from Microsoft PowerToys (© Microsoft Corporation). See `LICENSE` and `NOTICE.md`.
