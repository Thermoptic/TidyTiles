# TidyTiles

A small, portable window-zone manager for Windows 10/11 — a standalone fork of
[PowerToys FancyZones](https://github.com/microsoft/PowerToys/tree/main/src/modules/fancyzones)
(forked from tag `v0.102.3290`).

- **Portable:** no installer, no registry use unless you enable "Start with Windows", no `%LOCALAPPDATA%` use. All settings, layouts and logs live in `config\` next to the exe,
  nowhere else (there is no `%LOCALAPPDATA%` fallback; keep the folder writable).
- **Light:** native C++ core, statically linked CRT (no redistributables needed), no telemetry.
- **Side by side with PowerToys:** all mutex/event names are different. Note that both programs register the same
  default editor hotkey (Win+`) and both react to window dragging, so don't run both with zones enabled at once.

> Status: **Phase 4** (own native layout editor built into the exe; the 160 MB WPF editor is now optional).

## Layout of a build
```
TidyTiles.exe            tray + zone engine + native layout editor (~1 MB)
editor\TidyTiles.Editor.exe  optional "advanced editor" (WPF, self-contained, ~160 MB; only in the -full zip)
config\                  created on first run: settings.json, *-layouts.json, Logs\
```
Two zips: `TidyTiles-<ver>-x64.zip` (lite, 0.5 MB) and `TidyTiles-<ver>-x64-full.zip` (with the WPF editor, 64 MB).

## The native editor
Opens with the hotkey or tray icon (flat swatch-column design (one colour per layout, Helvetica Neue/Arial bold), drawn with GDI+). Choose a monitor, pick a template (focus/columns/rows/grid/priority grid/none, with zone
count and spacing) or a custom layout, and press *Apply to this monitor* (double-click also applies). *New grid...* creates a
rows x columns layout; drag the orange dividers of a custom grid to resize; *Rename*/*Delete* manage custom layouts.
Not in the native editor: merging/splitting cells, canvas layouts (edit them in the advanced editor if you have the full zip;
existing canvas layouts are shown and can be applied) and zones spanning several monitors.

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
*Advanced layout editor (WPF)* (only if `editor\` exists), *Open config folder*, *Exit*. If the zone engine crashes it is restarted automatically (it stops after 5 crashes in a minute and
the menu then offers *Restart zone engine*).

Note: "Start with Windows" starts TidyTiles normally (not elevated). Autostart as administrator would need a scheduled task and is not implemented.

## Release package
```powershell
powershell -ExecutionPolicy Bypass -File tools\package.ps1     # build + zip -> out\dist\TidyTiles-<version>-x64.zip
powershell -ExecutionPolicy Bypass -File tools\measure.ps1     # folder size + idle RAM/CPU of the staged package
```
`.github/workflows/release.yml` does the same on GitHub (untested until the repo is pushed).

### Measured (v0.1.0, Windows 10 22H2, x64, one 1080p-class monitor, idle, no PowerToys zones active)
| | |
|---|---|
| Zip (lite, Phase 4) | 0.5 MB (full with WPF editor: 64.5 MB) |
| Unpacked | lite 1.1 MB; full 160.2 MB (`editor\` 159.1 MB: self-contained .NET 10 + WPF, 260 files) |
| Native editor (only while open) | ~12 MB working set (WPF editor: ~165 MB) |
| Tray process | working set 9.3 MB, private 2.1 MB |
| Zone engine | working set ~0.4 MB after trim (see below), **private/committed 47.6 MB** |
| Idle CPU | 0.00 s per 10 s |
| Editor (only while open) | ~165 MB working set |

How to read the RAM numbers: the zone engine trims its working set 3 s after start and then once a minute, so Task Manager
shows a very small value at idle; the committed private memory (~48 MB: WinRT, WMI monitor lookup, Direct2D/DWM runtime) is
what is left and can be paged out. Zone overlays (Direct2D) are now created on the first drag instead of at start.
Reducing the 48 MB further would mean replacing WMI/WinRT usage in the core. The WPF editor used to dominate the folder size;
the native editor (Phase 4) removes it from the default package.

## License
MIT. Contains code from Microsoft PowerToys (© Microsoft Corporation). See `LICENSE` and `NOTICE.md`.
