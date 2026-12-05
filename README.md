# TidyTiles

A small, portable window-zone manager for Windows 10/11 — a standalone fork of
[PowerToys FancyZones](https://github.com/microsoft/PowerToys/tree/main/src/modules/fancyzones)
(forked from tag `v0.102.3290`).

- **Portable:** no installer, no registry, no `%LOCALAPPDATA%` use. All data lives in `config\` next to the exe
  (falls back to `%LOCALAPPDATA%\TidyTiles` only if that folder is read-only).
- **Light:** native C++ core, statically linked CRT (no redistributables needed), no telemetry.
- **Side by side with PowerToys:** all mutex/event names are different. Note that both programs register the same
  default editor hotkey (Win+`) and both react to window dragging, so don't run both with zones enabled at once.

> Status: **Phase 1** (core + editor build and run). Tray icon, settings window and auto-restart are Phase 2.

## Layout of a build
```
TidyTiles.exe            native core (~1 MB)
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

## Using it (Phase 1)
Run `TidyTiles.exe`. Hold **Shift** while dragging a window to snap it into a zone. Press the editor hotkey
(default **Win+`**) to open the layout editor. There is no tray icon yet; stop it with Task Manager.

## License
MIT. Contains code from Microsoft PowerToys (© Microsoft Corporation). See `LICENSE` and `NOTICE.md`.
