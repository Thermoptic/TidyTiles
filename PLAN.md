# TidyTiles – Fas 0: analys och plan

Källa: PowerToys **v0.102.3290** (senaste stabila release, 2026-12-01). Hämtad som sparse/shallow-klon i `upstream/PowerToys` (endast referens, hamnar inte i vårt repo).

## 1. Hur FancyZones faktiskt hänger ihop

```
PowerToys.exe (runner)  ──loadar──►  FancyZonesModuleInterface.dll   (hotkey, start/stopp, settings-UI-brygga)
                                          │ startar med runnerns PID
                                          ▼
                                    FancyZones.exe  (kärnan, ~native, FancyZonesLib.lib)
                                          │ ShellExecute (vid event FANCY_ZONES_EDITOR_TOGGLE_EVENT)
                                          ▼
                                    PowerToys.FancyZonesEditor.exe  (WPF, .NET 10)
Kommunikation kärna ↔ editor: enbart JSON-filer + editor-parameters.json + exit-event (FZE_EXIT_EVENT)
```

**Viktig upptäckt:** snabbtangenten för editorn (Win+`) och på/av registreras av *runnern/modulgränssnittet*, inte av FancyZones.exe. I TidyTiles måste vår egen tray-exe (Fas 2) ta över `RegisterHotKey` + att signalera eventet. Fasta kontraktet filer+events gör att editorn är fullt utbytbar.

### Kärnan (C++), beroenden som faktiskt används
| Beroende | Används av | Åtgärd i fork |
|---|---|---|
| `common/logger` (spdlog) | nästan allt | **Behåll**, men förenkla: fil-logg bredvid exe, av som standard/nivå warn |
| `common/SettingsAPI` (`settings_helpers`, `FileWatcher`, `settings_objects`) | all data + settings | **Behåll & skriv om** `get_root_save_folder_location()` → `<exe>\config` |
| `common/utils` (json, winapi_error, process_path, window, excluded_apps, resources, string_utils, elevation, EventWaiter, ProcessWaiter, UnhandledExceptionHandler, MsWindowsSettings) | brett | **Behåll** de som behövs, kopiera som egen `src/util/` |
| `common/Display` (dpi_aware) | 6 filer | Behåll |
| `common/hooks` (WinHookEvent, LowlevelKeyboardEvent) | FancyZones.h, main | Behåll |
| `common/Telemetry` + `EtwTrace` + `FancyZonesLib/trace.*` (28 `Trace::`-anrop) | överallt | **Ta bort**, ersätt `trace.h` med tomma inline-stubbar först, städa sen |
| `common/utils/gpo.h` + GPOWrapper | main.cpp, editor | **Ta bort** |
| `common/notifications` (toast) | FancyZones.cpp, WindowMouseSnap | **Ta bort**, ersätt med tray-balloon/ingenting |
| `common/interop/shared_constants.h` | event-namn | Behåll bara FancyZones-konstanterna, **byt namn** |
| `common/version` | .rc | Egen version.h |
| NuGet: **Microsoft.Windows.CppWinRT 2.0.250303.1**, **Microsoft.Windows.ImplementationLibrary (WIL) 1.0.260126.7** | pch.h, ZonesOverlay, Colors (UISettings) | Behåll (header-only/statisk, ingen runtime-kostnad) |
| **spdlog** (git-submodule i `deps/`, ej med i klonen) | logger | Hämtas separat, pinnas till samma version som upstream |
| `wbemuuid`, `shcore`, `dwmapi`, `uxtheme`, `DbgHelp`, `shlwapi` | länk-libs | Systembibliotek, OK. `wbemuuid` kan troligen bort (WMI i telemetri) |

Storlek på källträdet vi rör: FancyZonesLib 563 KB (91 filer), FancyZones 22 KB, editor 504 KB, FancyZonesEditorCommon 27 KB, ~150 filer i common/ vi plockar delar av.
Länkning: `/MT` (statisk CRT) redan i upstream → inga redistributables. 

### Editorn (C#/WPF) – beroenden
- `ManagedCommon` (Logger, ThemeManager), `Common.UI`, `PowerToys.Interop` (event-konstanter, NativeEventWaiter), `GPOWrapperProjection`, `ManagedTelemetry`, paketen **ModernWpfUI 0.9.4** och **System.IO.Abstractions**.
- `FancyZonesPaths.cs` har hårdkodad `%LOCALAPPDATA%\Microsoft\PowerToys\FancyZones` → ändras till `<exe>\config` (läses via argument/relativ sökväg).
- Mål: `net10.0-windows`, self-contained, win-x64/arm64.

## 2. Föreslagen mappstruktur (eget repo)
```
TidyTiles/
  TidyTiles.sln
  LICENSE                  (MIT, Microsoft Corporation behålls) 
  NOTICE.md                (upphovsrätt PowerToys + spdlog/WIL/CppWinRT/ModernWpfUI)
  README.md  ARCHITECTURE.md
  src/
    core/        ← FancyZonesLib (zon-logik, hooks, överlägg)         [upstream-härlett]
    app/         ← TidyTiles.exe: wWinMain, tray, hotkeys, restart-watchdog, settings-fönster (Fas 2)
    common/      ← logger, settings (portabel sökväg), utils, hooks, dpi
    editor/      ← WPF-editorn (tills ev. ersatt) + EditorCommon
  deps/          ← spdlog (pinnad), nuget-restore i packages/
  tools/         ← build.ps1, package.ps1, measure.ps1
  upstream/      ← (gitignorerad) referensklon av PowerToys-taggen
```
Portabel data: `<exe-mapp>\config\` (settings.json, applied-layouts.json, custom-layouts.json, layout-templates.json, layout-hotkeys.json, default-layouts.json, editor-parameters.json) + `config\logs\`. Fallback om mappen är skrivskyddad: `%LOCALAPPDATA%\TidyTiles\` (loggas tydligt, visas i tray).
Namn på mutex/events: `Local\TidyTiles_*` med nya GUID:er så parallellkörning med PowerToys fungerar. Fönsterklassnamn och `HKCU\Run`-nyckeln får också unika namn.

## 3. Vad som krävs på din dator (kontrollerat nu)
| Verktyg | Status |
|---|---|
| Visual Studio 2022 / Build Tools (MSVC v143) | ❌ **saknas** |
| Windows SDK 10.0.26100 | ❌ saknas (följer med VS-installationen) |
| .NET SDK 10 (editorn är net10.0) | ❌ saknas |
| CMake / nuget.exe | ❌ saknas (behövs inte: MSBuild restore räcker) |
| Git 2.56 | ✅ |
| Ledigt utrymme på C: | **~9,4 GB** – knappt |

Att installera (kan göras med `winget`, jag kör det först efter ditt OK):
1. **Visual Studio 2022 Build Tools** med workloads *Desktop development with C++* (MSVC v143, Windows 11 SDK 26100, C++ ATL ej nödvändigt) och *.NET desktop build tools*. ≈ 6–8 GB.
2. **.NET 10 SDK** ≈ 0,5–1 GB.
Build-system: **en enda `.sln` med `.vcxproj` + `.csproj`** (MSBuild). CMake ger ingen vinst här: C++/WinRT, WIL (NuGet), resursgenerering och WPF-projektet är MSBuild-native.

## 4. Editorn – alternativ
| | (a) WPF self-contained | (b) framework-dependent | (c) egen C++/Win32-editor |
|---|---|---|---|
| Storlek | ≈ 150–200 MB osparat (WPF kan inte trimmas); ~60–70 MB som zip (uppskattning, mäts i Fas 1) | ≈ 3–5 MB | ≈ 0,3–1 MB tillägg |
| Portabilitet | ✅ helt | ❌ kräver .NET 10 Desktop Runtime installerad | ✅ |
| RAM (editorn öppen) | ~80–150 MB, men bara medan den är öppen | samma | ~10–20 MB |
| Arbete | minimalt (byt sökväg, plocka bort telemetri/GPO) | minimalt | **stort** (rutnät/canvas-redigering, DPI, flerskärm, drag/split/merge) |
| Funktioner direkt | alla | alla | byggs om stegvis |
| Egna features | C#/XAML, lätt | lätt | mer kod, full kontroll |

**Rekommendation: (a) i Fas 1–3, med en tydlig sömlinje mot (c).** (a) uppfyller portabilitet (mål 2) och ger full funktion direkt; storleken (mål 1) betalas bara på disk – RAM är noll i viloläge eftersom editorn startas på begäran. Eftersom kärnan och editorn bara pratar via JSON-filer + events kan vi senare byta ut editorn mot en egen C++/Win32-editor utan att röra kärnan; den arbetet läggs som Fas 4. (b) bryter ditt krav och rekommenderas inte.

## 5. Risker / öppna punkter
- **Diskutrymme** (se ovan) är den största praktiska risken.
- spdlog är en submodule som inte följde med sparse-klonen; hämtas separat i Fas 1.
- Förhöjda fönster: FancyZones kan bara flytta admin-fönster om TidyTiles själv körs som admin (Fas 2, via omstart med `runas`; autostart som admin kräver schemalagd uppgift – beslut senare, `HKCU\Run` startar inte förhöjt utan UAC-prompt).
- Upstream är i snabb rörelse; vi forkar en fast tagg och cherry-pickar vid behov.
- Windows 10: WinRT `UISettings` m.m. fungerar; testas av dig på W10+W11 efter varje fas.
