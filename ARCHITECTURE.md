# Architecture

```
TidyTiles.exe (one binary, two modes)
 ├─ supervisor (default, ~9 MB RAM): src/app/Supervisor.cpp  tray icon + menu, watchdog,
 │             autostart (HKCU Run), elevation relaunch;  src/app/SettingsWindow.cpp  settings UI
 │             └─ starts and restarts:  TidyTiles.exe --core <supervisor pid>
 └─ core (--core): src/app/FancyZonesApp (hooks) + src/core (FancyZones logic: zones, layouts,
               snapping, overlay, settings, JSON data) + src/common (spdlog logger, SettingsAPI with
               portable paths + FileWatcher, utils, hooks, dpi)
                     │ ShellExecute  --config "<config folder>"; writes editor-parameters.json
                     ▼
              editor\TidyTiles.Editor.exe (WPF, .NET 10, only while open)
              reads/writes the layout JSON files; the core reloads them with FileWatcher
              The settings window writes settings.json the same way.
```

The core and editor only communicate through **files in `config\`** plus two named events
(`src/common/interop/shared_constants.h`). That contract is why the editor can later be replaced
(done in Phase 4: `src/app/NativeEditor.cpp`, launched by the core as `TidyTiles.exe --editor`) without touching the core.
The core launches the native editor by default; the WPF editor (`editor\`, optional) is used only when the tray's
"Advanced layout editor" signals `ADVANCED_EDITOR_EVENT`.

## Where to add things
| I want to… | Put it in |
|---|---|
| change snapping/zone behaviour | `src/core/` (`WorkArea`, `Layout`, `WindowMouseSnap`, `WindowKeyboardSnap`, `FancyZones.cpp`) |
| add a setting | `src/core/SettingsConstants.h` (key) → `Settings.cpp/h` (parse) → use via `FancyZonesSettings::settings()` |
| add a hotkey | `FancyZones.cpp` (`HotkeyId`, `UpdateHotkey`, `WM_HOTKEY` handling) |
| new UI strings | `src/core/strings.h` |
| tray menu entries, watchdog, autostart | `src/app/Supervisor.cpp` |
| a row in the settings window | arrays at the top of `src/app/SettingsWindow.cpp` (key + default must match `src/core/Settings.cpp`) |
| change where data is stored | `src/common/SettingsAPI/settings_helpers.cpp` (+ `FancyZonesPaths.cs` for the editor) |
| change the everyday layout editor | `src/app/NativeEditor.cpp` (Win32/GDI; templates, new/rename/delete grid, drag dividers, apply per monitor) |
| change the advanced editor (merge/split cells, canvas) | `src/editor/TidyTiles.Editor/` (XAML/C#); shared JSON models in `src/editor/EditorCommon/` |
| rename events/mutex | `shared_constants.h` **and** `App.xaml.cs` (exit event) |

## Conventions and decisions
- **One native project** (`TidyTiles.vcxproj`) instead of PowerToys' many; common code keeps its original folder
  names so upstream diffs stay readable. Core files use a precompiled header (`src/core/pch.h`).
- **No telemetry:** `src/core/trace.h` is an empty shim of the original `Trace::` calls (delete call sites over time).
- **Strings:** English only, compiled in (`strings.h`), no .resx/.rc pipeline for the core.
  The editor still uses its own `Properties/Resources.resx`.
- **Logging:** spdlog, default level `warn`, file `config\Logs\tidytiles_<date>.log` (7 days). Change the level in
  `config\log_settings.json` (`{"logLevel":"trace"}`).
- **spdlog** is vendored in `deps/spdlog` and built in the same project. `logger.h` wraps format strings in
  `fmt::runtime()` because MSVC rejects spdlog's compile-time format checking with wide strings.
- **Editor location:** `editor\` subfolder, so the main folder only contains the exe and `config\`.
- Upstream reference clone lives in `upstream/` (git-ignored; see `NOTICE.md` for the tag).

## Known leftovers from upstream (candidates for cleanup)
- `Workspaces` window-property check in `FancyZonesWindowProperties.cpp` (harmless).
- `Trace::` call sites (28) and the editor's `Properties/Resources.resx` strings that mention PowerToys.
- The editor's settings button runs `TidyTiles.exe --settings`, which signals the running supervisor.
