#include "pch.h"
#include "WindowMouseSnap.h"

#include <core/FancyZonesData/AppZoneHistory.h>
#include <core/FancyZonesWindowProcessing.h>
#include <core/FancyZonesWindowProperties.h>
#include <core/Settings.h>
#include <core/WindowUtils.h>
#include <core/WorkArea.h>

#include <core/trace.h>

#include <common/utils/elevation.h>
#include <common/logger/logger.h>
#include <common/utils/winapi_error.h>
#include <common/utils/resources.h>

WindowMouseSnap::WindowMouseSnap(HWND window, const std::unordered_map<HMONITOR, std::unique_ptr<WorkArea>>& activeWorkAreas) :
    m_window(window),
    m_activeWorkAreas(activeWorkAreas),
    m_currentWorkArea(nullptr),
    m_snappingMode(false)
{
    m_windowProperties.hasNoVisibleOwner = !FancyZonesWindowUtils::HasVisibleOwner(m_window);
}

WindowMouseSnap::~WindowMouseSnap()
{
    ResetWindowTransparency();
}

std::unique_ptr<WindowMouseSnap> WindowMouseSnap::Create(HWND window, const std::unordered_map<HMONITOR, std::unique_ptr<WorkArea>>& activeWorkAreas)
{
    if (FancyZonesWindowUtils::IsCursorTypeIndicatingSizeEvent() || !FancyZonesWindowProcessing::IsProcessableManually(window))
    {
        return nullptr;
    }

    if (!is_process_elevated() && IsProcessOfWindowElevated(window))
    {
        Logger::warn(L"Cannot snap an elevated window, TidyTiles is not running as administrator.");
        return nullptr;
    }

    return std::unique_ptr<WindowMouseSnap>(new WindowMouseSnap(window, activeWorkAreas));
}

bool WindowMouseSnap::MoveSizeStart(HMONITOR monitor, bool isSnapping)
{
    auto iter = m_activeWorkAreas.find(monitor);
    if (iter == end(m_activeWorkAreas))
    {
        return false;
    }

    m_currentWorkArea = iter->second.get();

    SwitchSnappingMode(isSnapping);

    if (m_currentWorkArea)
    {
        m_currentWorkArea->Unsnap(m_window);
    }
    
    return true;
}

void WindowMouseSnap::MoveSizeUpdate(HMONITOR monitor, POINT const& ptScreen, bool isSnapping, bool isSelectManyZonesState)
{
    // Enter snapping mode before calculating highlights. The transition resets m_highlightedZones;
    // doing it after Update discards the zone selected by the first Shift-triggered update and makes
    // snapping depend on an otherwise unnecessary second mouse move.
    SwitchSnappingMode(isSnapping);

    auto iter = m_activeWorkAreas.find(monitor);
    if (isSnapping && iter != m_activeWorkAreas.end())
    {
        // The drag has moved to a different monitor.
        // Change work area
        if (iter->second.get() != m_currentWorkArea)
        {
            m_highlightedZones.Reset();

            if (m_currentWorkArea)
            {
                if (!FancyZonesSettings::settings().showZonesOnAllMonitors)
                {
                    m_currentWorkArea->HideZones();
                }
                else
                {
                    m_currentWorkArea->ShowZones({}, m_window);
                }
            }
            
            m_currentWorkArea = iter->second.get();
        }

        if (m_currentWorkArea)
        {
            POINT ptClient = ptScreen;
            MapWindowPoints(nullptr, m_currentWorkArea->GetWorkAreaWindow(), &ptClient, 1);
            const bool redraw = m_highlightedZones.Update(m_currentWorkArea->GetLayout().get(), ptClient, isSelectManyZonesState);
            if (redraw)
            {
                m_currentWorkArea->ShowZones(m_highlightedZones.Zones(), m_window);
            }
        }
    }
}

void WindowMouseSnap::MoveSizeEnd()
{
    if (m_snappingMode)
    {
        if (FancyZonesWindowUtils::IsWindowMaximized(m_window))
        {
            // Abort the zoning, this is a Chromium based tab that is merged back with an existing window
            // or if the window is maximized by Windows when the cursor hits the screen top border
        }
        else if (m_currentWorkArea)
        {
            m_currentWorkArea->Snap(m_window, m_highlightedZones.Zones());
        }
    }
    else
    {
        FancyZonesWindowUtils::ResetRoundCornersPreference(m_window);
        if (FancyZonesSettings::settings().restoreSize)
        {
            if (FancyZonesWindowUtils::IsCursorTypeIndicatingSizeEvent())
            {
                ::RemoveProp(m_window, ZonedWindowProperties::PropertyRestoreSizeID);
            }
            else if (!FancyZonesWindowUtils::IsWindowMaximized(m_window))
            {
                FancyZonesWindowUtils::RestoreWindowSize(m_window);
            }
        }
    }

    SwitchSnappingMode(false);
}

void WindowMouseSnap::Abort()
{
    // End the drag WITHOUT snapping the window into a zone. Used when the dragged
    // window is destroyed mid-drag: snapping a now-dead HWND would corrupt zone
    // state, so we only tear down the overlays, highlights, and transparency.
    SwitchSnappingMode(false);
}

void WindowMouseSnap::SwitchSnappingMode(bool isSnapping)
{
    if (!m_snappingMode && isSnapping) // turn on
    {
        m_highlightedZones.Reset();
        SetWindowTransparency();

        if (FancyZonesSettings::settings().showZonesOnAllMonitors)
        {
            for (const auto& [_, workArea] : m_activeWorkAreas)
            {
                if (workArea)
                {
                    workArea->ShowZones({}, m_window);
                }
            }
        }
        else if (m_currentWorkArea)
        {
            m_currentWorkArea->ShowZones({}, m_window);
        }

        if (m_currentWorkArea)
        {
            m_currentWorkArea->Unsnap(m_window);
            Trace::WorkArea::MoveOrResizeStarted(m_currentWorkArea->GetLayout().get(), m_currentWorkArea->GetLayoutWindows());
        }
    }
    else if (m_snappingMode && !isSnapping) // turn off
    {
        ResetWindowTransparency();
        m_highlightedZones.Reset();

        // Hide all layouts (regardless of settings)
        for (auto& [_, workArea] : m_activeWorkAreas)
        {
            if (workArea)
            {
                workArea->HideZones();
            }
        }

        if (m_currentWorkArea)
        {
            Trace::WorkArea::MoveOrResizeEnd(m_currentWorkArea->GetLayout().get(), m_currentWorkArea->GetLayoutWindows());
        }
    }

    m_snappingMode = isSnapping;
}

void WindowMouseSnap::SetWindowTransparency()
{
    if (FancyZonesSettings::settings().makeDraggedWindowTransparent)
    {
        m_windowProperties.exstyle = GetWindowLong(m_window, GWL_EXSTYLE);

        SetWindowLong(m_window, GWL_EXSTYLE, m_windowProperties.exstyle | WS_EX_LAYERED);

        if (!GetLayeredWindowAttributes(m_window, &m_windowProperties.crKey, &m_windowProperties.alpha, &m_windowProperties.dwFlags))
        {
            Logger::error(L"Window transparency: GetLayeredWindowAttributes failed, {}", get_last_error_or_default(GetLastError()));
            return;
        }

        if (!SetLayeredWindowAttributes(m_window, 0, (255 * 50) / 100, LWA_ALPHA))
        {
            Logger::error(L"Window transparency: SetLayeredWindowAttributes failed, {}", get_last_error_or_default(GetLastError()));
            return;
        }

        m_windowProperties.transparencySet = true;
    }
}

void WindowMouseSnap::ResetWindowTransparency()
{
    if (FancyZonesSettings::settings().makeDraggedWindowTransparent && m_windowProperties.transparencySet)
    {
        bool reset = true;
        if (!SetLayeredWindowAttributes(m_window, m_windowProperties.crKey, m_windowProperties.alpha, m_windowProperties.dwFlags))
        {
            Logger::error(L"Window transparency: SetLayeredWindowAttributes failed, {}", get_last_error_or_default(GetLastError()));
            reset = false;
        }

        if (SetWindowLong(m_window, GWL_EXSTYLE, m_windowProperties.exstyle) == 0)
        {
            Logger::error(L"Window transparency: SetWindowLong failed, {}", get_last_error_or_default(GetLastError()));
            reset = false;
        }

        m_windowProperties.transparencySet = !reset;
    }
}

void WindowMouseSnap::RedrawZones(POINT const& ptScreen)
{
    if (!m_snappingMode || !m_currentWorkArea)
    {
        return;
    }

    // MoveSizeUpdate only repaints when the highlighted zones change, which is not the case when the
    // layout was just replaced and the cursor still hits "the same" zone (or none): the overlay would
    // keep showing the previous layout.
    POINT ptClient = ptScreen;
    MapWindowPoints(nullptr, m_currentWorkArea->GetWorkAreaWindow(), &ptClient, 1);
    m_highlightedZones.Update(m_currentWorkArea->GetLayout().get(), ptClient, false);
    m_currentWorkArea->ShowZones(m_highlightedZones.Zones(), m_window);
}
