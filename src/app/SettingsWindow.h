// Small native settings window. Reads and writes the same settings.json the core watches
// (PowerToys FancyZones format), so changes apply immediately without restarting.
#pragma once
#include <windows.h>

namespace SettingsWindow
{
    // Opens the window, or brings it to the front if it is already open.
    void Show(HINSTANCE instance);

    // Call from the message loop; returns true if the message was handled (dialog keyboard navigation).
    bool HandleMessage(MSG* msg);
}
