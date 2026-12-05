// TidyTiles: telemetry removed. This header keeps the call sites of the original
// PowerToys code compiling; every function is an empty inline no-op and can be
// deleted together with its call sites over time.
#pragma once
#include <windows.h>
#include <string>

struct Settings;
class Layout;
class LayoutAssignedWindows;

class Trace
{
public:
    class FancyZones
    {
    public:
        static void EnableFancyZones(bool) noexcept {}
        static void OnKeyDown(DWORD, bool, bool, bool) noexcept {}
        static void DataChanged() noexcept {}
        static void EditorLaunched(int) noexcept {}
        static void Error(const DWORD, std::wstring, std::wstring) noexcept {}
        static void QuickLayoutSwitched(bool) noexcept {}
        static void SnapNewWindowIntoZone(Layout*, const LayoutAssignedWindows&) noexcept {}
        static void KeyboardSnapWindowToZone(Layout*, const LayoutAssignedWindows&) noexcept {}
    };

    static void SettingsTelemetry(const Settings&) noexcept {}
    static void VirtualDesktopChanged() noexcept {}

    class WorkArea
    {
    public:
        enum class InputMode
        {
            Keyboard,
            Mouse
        };

        static void KeyUp(WPARAM) noexcept {}
        static void MoveOrResizeStarted(Layout*, const LayoutAssignedWindows&) noexcept {}
        static void MoveOrResizeEnd(Layout*, const LayoutAssignedWindows&) noexcept {}
        static void CycleActiveZoneSet(Layout*, const LayoutAssignedWindows&, InputMode) noexcept {}
    };
};
