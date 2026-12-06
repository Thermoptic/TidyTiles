# TidyTiles

![TidyTiles layout editor](docs/screenshot.png)

**TidyTiles is a small, portable window-zone manager for Windows 10/11.** You define a layout of zones on your screen,
hold **Shift** while dragging a window, and the window snaps neatly into the zone you drop it on. It is a standalone fork of
[PowerToys FancyZones](https://github.com/microsoft/PowerToys/tree/main/src/modules/fancyzones) (forked from tag `v0.102.3290`)
with its own editor, built into a single ~1 MB exe.

## Why you want it

- **A tidy desktop without effort.** Instead of resizing windows by hand, drag them into place. Editor on the left, browser
  top right, terminal bottom right: always the same, always aligned.
- **Better than Windows' own snapping.** Windows Snap offers a few fixed splits. TidyTiles lets you design any layout,
  with as many zones as you like, and have a different one on every monitor.
- **Ultrawide and multi-monitor friendly.** Layouts are remembered per monitor, so a three-monitor desk comes back exactly as
  you left it after a restart.
- **Nothing to install.** Unzip, run, done. All settings sit in a `config\` folder next to the exe, so it works from a USB stick
  or a synced folder and leaves nothing behind.
- **Light.** Native C++, no runtime to install, no telemetry, ~0.00 s CPU when idle.

## Small, light and portable

| | |
|---|---|
| **Size** | `TidyTiles.exe` is **about 1.25 MB (1,278 KB)**; the download zip is about **0.6 MB (≈ 600 KB)**. One exe, nothing else to install. |
| **Memory** | About **10 MB** of RAM in Task Manager when idle (tray process ~9 MB, zone engine under 1 MB after trimming). Including memory Windows can page out, the engine commits ~49 MB. The editor adds ~12 MB, only while it is open. |
| **CPU** | **0.00 s** per 10 seconds when idle. It only does work while you drag a window or have the editor open. |
| **Portable** | Run it from any folder, a USB stick or a synced drive. Every setting, layout and log is a JSON file in `config\` next to the exe. Nothing goes to `%APPDATA%`, `%LOCALAPPDATA%` or the registry (except one `Run` value if you tick *Start with Windows*). Delete the folder and it is gone. |
| **No dependencies** | Native C++, statically linked. No .NET, no VC++ redistributable, no telemetry. |

## Key features

| Feature | What it does |
|---|---|
| **Shift + drag to snap** | Hold Shift while dragging any window. The zones of the layout appear over the screen; drop the window on a zone (or several, to span them) and it fills it. |
| **Mouse wheel switches layout while dragging** | While the zones are showing, scroll the wheel to flip through all your layouts, in the same order as the list in the editor, and the overlay updates instantly. |
| **A colour per layout** | Every layout has its own colour, shown on its card and on the zones over your desktop, together with the zone number, name and HEX value, so you always know which layout you are in. |
| **Adjustable overlay transparency** | The **OPACITY** setting runs from 0 (solid colour) to 100 (invisible) in steps of 10, so the overlay is as strong or as subtle as you like. |
| **Layout cards** | The editor shows one tall card per layout. Click to select, double-click to apply it to the current monitor. Drag a card to **reorder** the list; the order is saved and also used by the mouse wheel. |
| **Right-click menu** | Right-click a card for *Apply*, *Edit grid*, *Rename*, *Make a copy*, *Change color* (12 colours) and *Delete*. Built-in layouts can be renamed, copied and deleted too (deleted ones can be brought back by right-clicking an empty spot in the list). |
| **Ready-made starting points** | **+ NEW GRID** opens six presets: *Uno* (one centred zone), *Akimbo* (two columns), *Trinity*, *Quartet* (2 x 2), *Quintet* and *Sextet* (3 x 2). Pick one, then reshape it. |
| **Full-screen grid editor** | **EDIT GRID** dims the whole screen and lets you draw the layout directly on a snapping lattice: move zones, resize them by their edges and corners, add and delete zones, undo. Save or Cancel with the buttons in the bottom right corner. The **GRID** setting changes how fine the lattice is. |
| **Zones and spacing** | Built-in templates (focus, columns, rows, grid, priority grid) have adjustable **ZONES** count and **SPACING** between zones. |
| **Remembers each monitor** | Pick which monitor you are editing at the top right; every monitor keeps its own layout, also across restarts, even if Windows renumbers the monitors. |
| **Remembers the window** | The editor reopens at the same position and size (or maximised) as you left it, and can be resized by its edges. |
| **Up to 12 layouts** | The list holds at most 12 layouts, which keeps it easy to scan and to cycle through with the wheel. |
| **Portable** | All settings, layouts and logs are JSON files in `config\` next to the exe. Nothing is written to `%APPDATA%`, `%LOCALAPPDATA%` or the registry unless you tick *Start with Windows*. |
| **Robust tray app** | Lives in the tray. If the zone engine ever crashes it is restarted automatically. Can run elevated to snap elevated windows. |

## First run
A fresh install starts with a ready-made set of layouts (Focus, Rows, Grid, Columns, Priority grid, Akimbo) in a chosen order and
colours, the overlay opacity and lattice density preset, and the editor opens centred. These defaults are written to `config\`
only for files that do not exist yet, so your own changes are never overwritten; delete a file in `config\` to get its default back.

## Using it

Run `TidyTiles.exe`; it lives in the tray.

1. Press **Win+`** (or double-click the tray icon) to open the layout editor.
2. Choose the monitor, pick a layout card and press **Apply** (or double-click the card).
3. Hold **Shift** while dragging a window and drop it on a zone. Scroll the wheel to try other layouts on the fly.

Tray menu: *Open layout editor*, *Settings...*, *Start with Windows* (writes one `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`
value, the only registry use, and only when you tick it), *Run as administrator* (restarts elevated after a UAC prompt),
*Open config folder*, *Exit*.

"Start with Windows" starts TidyTiles normally (not elevated). Autostart as administrator would need a scheduled task and is not implemented.

PowerToys: all mutex/event names are different, so both can be installed. Both register the same default editor hotkey (Win+`)
and both react to window dragging, so don't run both with zones enabled at once.

## What is in a build
```
TidyTiles.exe                tray + zone engine + native layout editor (~1 MB)
config\                      created on first run: settings.json, *-layouts.json, layout-meta.json, Logs\
```
One zip: `TidyTiles-<ver>-x64.zip` (about 0.6 MB, the whole program).

## Building
Requirements (all free):
- Visual Studio 2022 **Build Tools** with *Desktop development with C++* (MSVC v143 + Windows 11 SDK 26100)

- Internet access for the first NuGet restore (C++/WinRT, WIL, ModernWpfUI, System.IO.Abstractions)

```powershell
powershell -ExecutionPolicy Bypass -File tools\build.ps1            # Release x64, core + editor
powershell -ExecutionPolicy Bypass -File tools\build.ps1 -SkipEditor # core only (fast)
```
Output: `out\x64\Release\`. Build errors: `out\build.log`.

### Release package
```powershell
powershell -ExecutionPolicy Bypass -File tools\package.ps1     # build + zip -> out\dist\TidyTiles-<version>-x64.zip
powershell -ExecutionPolicy Bypass -File tools\measure.ps1     # folder size + idle RAM/CPU of the staged package
```
`.github/workflows/release.yml` does the same on GitHub.

### Measured (v0.2.1, Windows 10 22H2, x64, one 1080p-class monitor, idle, no PowerToys zones active)
| | |
|---|---|
| Zip | 0.6 MB |
| `TidyTiles.exe` | 1.25 MB (1,278 KB) |
| Native editor (only while open) | ~12 MB working set |
| Tray process | working set 9.3 MB, private 2.1 MB |
| Zone engine | working set ~0.4 MB after trim, **private/committed 48.9 MB** |
| Idle CPU | 0.00 s per 10 s |

The zone engine trims its working set 3 s after start and then once a minute, so Task Manager shows a very small value at idle;
the committed private memory (~49 MB: WinRT, WMI monitor lookup, Direct2D/DWM runtime) is what is left and can be paged out.
Zone overlays (Direct2D) are created on the first drag instead of at start.

## License
MIT. Contains code from Microsoft PowerToys (© Microsoft Corporation). See `LICENSE` and `NOTICE.md`.
