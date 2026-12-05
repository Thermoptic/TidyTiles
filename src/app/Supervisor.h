// TidyTiles tray + watchdog process.
//
// TidyTiles.exe runs in two modes from the same binary:
//   * supervisor (default): tray icon, settings window, autostart/elevation handling and a watchdog that
//     restarts the core if it crashes. Deliberately tiny: it installs no hooks and shows no overlays.
//   * core (--core <supervisor pid>): the FancyZones logic (see main.cpp / FancyZonesApp).
#pragma once
#include <windows.h>

namespace Supervisor
{
    struct Options
    {
        bool openSettingsOnStart = false;
    };

    // Runs the tray message loop. Returns true when the caller should start a NON-elevated copy of the
    // exe after releasing the single-instance mutex (user chose "Run as administrator" -> off).
    bool Run(HINSTANCE instance, const Options& options);
}
