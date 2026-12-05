// TidyTiles tray + watchdog process. See Supervisor.h.
#include "pch.h"
#include "Supervisor.h"
#include "SettingsWindow.h"
#include "resource.h"

#include <shellapi.h>
#include <deque>

#include <common/interop/shared_constants.h>
#include <common/utils/EventWaiter.h>
#include <common/utils/elevation.h>
#include <common/logger/logger.h>

namespace
{
    constexpr wchar_t kWindowClass[] = L"TidyTiles_TrayWindow";
    constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    constexpr wchar_t kRunValue[] = L"TidyTiles";

    constexpr UINT WM_TRAY = WM_APP + 1;
    constexpr UINT WM_CORE_EXITED = WM_APP + 2;
    constexpr UINT WM_OPEN_SETTINGS = WM_APP + 3;

    constexpr UINT_PTR TIMER_RESTART = 1;
    constexpr UINT_PTR TIMER_FORCE_QUIT = 2;

    // Crash loop protection: more than kMaxCrashes within kCrashWindowMs stops the restarts.
    constexpr size_t kMaxCrashes = 5;
    constexpr ULONGLONG kCrashWindowMs = 60 * 1000;

    enum MenuId : UINT
    {
        ID_EDITOR = 1,
        ID_EDITOR_ADVANCED,
        ID_SETTINGS,
        ID_AUTOSTART,
        ID_ADMIN,
        ID_CONFIG_FOLDER,
        ID_RESTART_CORE,
        ID_EXIT,
    };

    struct State
    {
        HINSTANCE instance = nullptr;
        HWND window = nullptr;
        UINT taskbarCreated = 0;
        HANDLE core = nullptr;
        HANDLE coreWait = nullptr;
        bool quitting = false;
        bool coreGivenUp = false;
        bool relaunchNonElevated = false;
        std::deque<ULONGLONG> crashTimes;
        EventWaiter settingsWaiter;
    } g;

    std::wstring ExePath()
    {
        wchar_t path[MAX_PATH];
        const DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
        return std::wstring(path, len);
    }

    // ---- autostart (HKCU\...\Run) ---------------------------------------------------------------

    std::wstring AutostartCommand()
    {
        return L"\"" + ExePath() + L"\"";
    }

    bool IsAutostartEnabled()
    {
        wchar_t value[1024];
        DWORD size = sizeof(value);
        if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, nullptr, value, &size) != ERROR_SUCCESS)
        {
            return false;
        }
        return _wcsicmp(value, AutostartCommand().c_str()) == 0;
    }

    void SetAutostart(bool enable)
    {
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        {
            Logger::error(L"Cannot open the Run registry key");
            return;
        }
        if (enable)
        {
            const std::wstring cmd = AutostartCommand();
            RegSetValueExW(key, kRunValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()), static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
        }
        else
        {
            RegDeleteValueW(key, kRunValue);
        }
        RegCloseKey(key);
    }

    // ---- tray icon ------------------------------------------------------------------------------

    void AddTrayIcon()
    {
        NOTIFYICONDATAW nid{ sizeof(nid) };
        nid.hWnd = g.window;
        nid.uID = 1;
        nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        nid.uCallbackMessage = WM_TRAY;
        nid.hIcon = LoadIconW(g.instance, MAKEINTRESOURCEW(IDI_APP));
        wcscpy_s(nid.szTip, L"TidyTiles");
        Shell_NotifyIconW(NIM_ADD, &nid);
    }

    void RemoveTrayIcon()
    {
        NOTIFYICONDATAW nid{ sizeof(nid) };
        nid.hWnd = g.window;
        nid.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &nid);
    }

    void Balloon(const wchar_t* title, const wchar_t* text)
    {
        NOTIFYICONDATAW nid{ sizeof(nid) };
        nid.hWnd = g.window;
        nid.uID = 1;
        nid.uFlags = NIF_INFO;
        nid.dwInfoFlags = NIIF_WARNING;
        wcscpy_s(nid.szInfoTitle, title);
        wcscpy_s(nid.szInfo, text);
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }

    // ---- core process management ----------------------------------------------------------------

    void CALLBACK OnCoreExited(PVOID, BOOLEAN)
    {
        PostMessageW(g.window, WM_CORE_EXITED, 0, 0);
    }

    bool StartCore()
    {
        const std::wstring exe = ExePath();
        std::wstring cmd = L"\"" + exe + L"\" --core " + std::to_wstring(GetCurrentProcessId());

        std::wstring dir = exe.substr(0, exe.find_last_of(L'\\'));
        STARTUPINFOW si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi))
        {
            Logger::error(L"Failed to start the core process. Error {}", GetLastError());
            return false;
        }
        CloseHandle(pi.hThread);
        g.core = pi.hProcess;
        RegisterWaitForSingleObject(&g.coreWait, g.core, OnCoreExited, nullptr, INFINITE, WT_EXECUTEONLYONCE);
        return true;
    }

    void ReleaseCoreHandles()
    {
        if (g.coreWait)
        {
            UnregisterWaitEx(g.coreWait, INVALID_HANDLE_VALUE);
            g.coreWait = nullptr;
        }
        if (g.core)
        {
            CloseHandle(g.core);
            g.core = nullptr;
        }
    }

    // Asks the core to exit through the same event the editor listens on (so an open editor closes too).
    void SignalExit()
    {
        HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, CommonSharedConstants::FZE_EXIT_EVENT);
        if (ev)
        {
            SetEvent(ev);
            CloseHandle(ev);
        }
    }

    void BeginQuit()
    {
        if (g.quitting)
        {
            return;
        }
        g.quitting = true;
        if (!g.core)
        {
            PostQuitMessage(0);
            return;
        }
        SignalExit();
        SetTimer(g.window, TIMER_FORCE_QUIT, 4000, nullptr); // core did not react: kill it
    }

    bool AdvancedEditorInstalled()
    {
        wchar_t exe[MAX_PATH];
        const DWORD len = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        return std::filesystem::exists(std::filesystem::path(std::wstring(exe, len)).parent_path() / L"editor" / L"TidyTiles.Editor.exe");
    }

    void OpenEditor(bool advanced = false)
    {
        HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, advanced ? CommonSharedConstants::ADVANCED_EDITOR_EVENT : CommonSharedConstants::FANCY_ZONES_EDITOR_TOGGLE_EVENT);
        if (ev)
        {
            SetEvent(ev);
            CloseHandle(ev);
        }
        else
        {
            Logger::warn(L"Editor event not available (is the core running?)");
        }
    }

    void RestartCoreNow()
    {
        g.coreGivenUp = false;
        g.crashTimes.clear();
        if (g.core)
        {
            SignalExit(); // WM_CORE_EXITED will start a fresh copy because we are not quitting
            g.coreGivenUp = false;
            return;
        }
        StartCore();
    }

    void OnCoreExit()
    {
        DWORD code = 0;
        if (g.core)
        {
            GetExitCodeProcess(g.core, &code);
        }
        ReleaseCoreHandles();

        if (g.quitting)
        {
            KillTimer(g.window, TIMER_FORCE_QUIT);
            PostQuitMessage(0);
            return;
        }

        if (code == 0)
        {
            // Clean exit that we did not ask for: either "restart core" or the core was told to exit elsewhere.
            if (g.crashTimes.empty() && !g.coreGivenUp)
            {
                StartCore();
            }
            return;
        }

        const ULONGLONG now = GetTickCount64();
        g.crashTimes.push_back(now);
        while (!g.crashTimes.empty() && now - g.crashTimes.front() > kCrashWindowMs)
        {
            g.crashTimes.pop_front();
        }

        Logger::error(L"Core exited unexpectedly with code {:#x}", code);
        if (g.crashTimes.size() > kMaxCrashes)
        {
            g.coreGivenUp = true;
            Balloon(L"TidyTiles", L"The zone engine keeps crashing and was stopped. Use the tray menu to restart it.");
            return;
        }
        SetTimer(g.window, TIMER_RESTART, 1000, nullptr);
    }

    // ---- elevation --------------------------------------------------------------------------------

    void RelaunchElevated()
    {
        const std::wstring exe = ExePath();
        const std::wstring args = L"--after " + std::to_wstring(GetCurrentProcessId());
        SHELLEXECUTEINFOW sei{ sizeof(sei) };
        sei.fMask = SEE_MASK_NOCLOSEPROCESS;
        sei.lpVerb = L"runas";
        sei.lpFile = exe.c_str();
        sei.lpParameters = args.c_str();
        sei.nShow = SW_SHOWNORMAL;
        if (ShellExecuteExW(&sei))
        {
            if (sei.hProcess)
            {
                CloseHandle(sei.hProcess);
            }
            BeginQuit();
        }
        else if (GetLastError() != ERROR_CANCELLED)
        {
            Logger::error(L"Failed to relaunch elevated. Error {}", GetLastError());
        }
    }

    // ---- menu -------------------------------------------------------------------------------------

    void ShowMenu()
    {
        const bool elevated = is_process_elevated();
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, ID_EDITOR, L"Open layout editor");
        if (AdvancedEditorInstalled())
        {
            AppendMenuW(menu, MF_STRING, ID_EDITOR_ADVANCED, L"Advanced layout editor (WPF)");
        }
        AppendMenuW(menu, MF_STRING, ID_SETTINGS, L"Settings...");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | (IsAutostartEnabled() ? MF_CHECKED : 0), ID_AUTOSTART, L"Start with Windows");
        AppendMenuW(menu, MF_STRING | (elevated ? MF_CHECKED : 0), ID_ADMIN, L"Run as administrator");
        AppendMenuW(menu, MF_STRING, ID_CONFIG_FOLDER, L"Open config folder");
        if (g.coreGivenUp)
        {
            AppendMenuW(menu, MF_STRING, ID_RESTART_CORE, L"Restart zone engine");
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, ID_EXIT, L"Exit");

        POINT pt;
        GetCursorPos(&pt);
        SetForegroundWindow(g.window); // required so the menu closes when clicking elsewhere
        const UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, g.window, nullptr);
        PostMessageW(g.window, WM_NULL, 0, 0);
        DestroyMenu(menu);

        switch (cmd)
        {
        case ID_EDITOR:
            OpenEditor();
            break;
        case ID_EDITOR_ADVANCED:
            OpenEditor(true);
            break;
        case ID_SETTINGS:
            SettingsWindow::Show(g.instance);
            break;
        case ID_AUTOSTART:
            SetAutostart(!IsAutostartEnabled());
            break;
        case ID_ADMIN:
            if (elevated)
            {
                g.relaunchNonElevated = true;
                BeginQuit();
            }
            else
            {
                RelaunchElevated();
            }
            break;
        case ID_CONFIG_FOLDER:
            ShellExecuteW(nullptr, L"open", PTSettingsHelper::get_root_save_folder_location().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case ID_RESTART_CORE:
            RestartCoreNow();
            break;
        case ID_EXIT:
            BeginQuit();
            break;
        }
    }

    LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
    {
        if (msg == g.taskbarCreated && g.taskbarCreated != 0)
        {
            AddTrayIcon(); // Explorer restarted
            return 0;
        }

        switch (msg)
        {
        case WM_TRAY:
            if (LOWORD(lparam) == WM_RBUTTONUP || LOWORD(lparam) == WM_CONTEXTMENU)
            {
                ShowMenu();
            }
            else if (LOWORD(lparam) == WM_LBUTTONDBLCLK)
            {
                OpenEditor();
            }
            return 0;
        case WM_CORE_EXITED:
            OnCoreExit();
            return 0;
        case WM_OPEN_SETTINGS:
            SettingsWindow::Show(g.instance);
            return 0;
        case WM_TIMER:
            if (wparam == TIMER_RESTART)
            {
                KillTimer(hwnd, TIMER_RESTART);
                if (!g.quitting && !g.core)
                {
                    StartCore();
                }
            }
            else if (wparam == TIMER_FORCE_QUIT)
            {
                KillTimer(hwnd, TIMER_FORCE_QUIT);
                if (g.core)
                {
                    TerminateProcess(g.core, 1);
                }
                PostQuitMessage(0);
            }
            return 0;
        case WM_QUERYENDSESSION:
            return TRUE;
        case WM_ENDSESSION:
            if (wparam)
            {
                SignalExit();
            }
            return 0;
        case WM_DESTROY:
            RemoveTrayIcon();
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
}

namespace Supervisor
{
    bool Run(HINSTANCE instance, const Options& options)
    {
        g.instance = instance;
        g.taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

        WNDCLASSW wc{};
        wc.lpfnWndProc = WndProc;
        wc.hInstance = instance;
        wc.lpszClassName = kWindowClass;
        RegisterClassW(&wc);
        g.window = CreateWindowExW(WS_EX_TOOLWINDOW, kWindowClass, L"TidyTiles", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);

        AddTrayIcon();
        g.settingsWaiter.start(CommonSharedConstants::SETTINGS_OPEN_EVENT, [](DWORD err) {
            if (err == ERROR_SUCCESS)
            {
                PostMessageW(g.window, WM_OPEN_SETTINGS, 0, 0);
            }
        });

        StartCore();
        if (options.openSettingsOnStart)
        {
            SettingsWindow::Show(instance);
        }

        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0)
        {
            if (SettingsWindow::HandleMessage(&msg))
            {
                continue;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        g.settingsWaiter.stop();
        ReleaseCoreHandles();
        DestroyWindow(g.window);
        return g.relaunchNonElevated;
    }
}
