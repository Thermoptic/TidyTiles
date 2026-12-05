// TidyTiles entry point. One exe, two modes (see Supervisor.h):
//   TidyTiles.exe                     tray + watchdog (the process users start)
//   TidyTiles.exe --core <ppid>       the zone engine, started and restarted by the supervisor
//   TidyTiles.exe --settings          open the settings window of the running instance (or start one)
//   TidyTiles.exe --after <pid>       internal: wait for <pid> to exit first (used when relaunching elevated)
// Derived from PowerToys FancyZones (MIT), Copyright (c) Microsoft Corporation.
#include "pch.h"

#include <shellapi.h>

#include <common/utils/window.h>
#include <common/utils/UnhandledExceptionHandler.h>
#include <common/utils/ProcessWaiter.h>
#include <common/utils/logger_helper.h>
#include <common/utils/resources.h>
#include <common/interop/shared_constants.h>

#include <core/FancyZones.h>
#include <core/FancyZonesWinHookEventIDs.h>
#include <core/ModuleConstants.h>

#include "FancyZonesApp.h"
#include "Supervisor.h"
#include "NativeEditor.h"

namespace
{
    struct Args
    {
        bool core = false;
        bool settings = false;
        bool editor = false;
        std::wstring parentPid;
        std::wstring afterPid;
    };

    Args ParseArgs()
    {
        Args result;
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        for (int i = 1; argv && i < argc; ++i)
        {
            const std::wstring a = argv[i];
            if (a == L"--core" && i + 1 < argc)
            {
                result.core = true;
                result.parentPid = argv[++i];
            }
            else if (a == L"--settings")
            {
                result.settings = true;
            }
            else if (a == L"--editor")
            {
                result.editor = true;
            }
            else if (a == L"--after" && i + 1 < argc)
            {
                result.afterPid = argv[++i];
            }
        }
        LocalFree(argv);
        return result;
    }

    int RunCore(const Args& args)
    {
        LoggerHelpers::init_logger(L"tidytiles", LogSettings::tidyTilesLoggerName);
        InitUnhandledExceptionHandler();

        if (!SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS))
        {
            Logger::warn(L"Failed to set process priority");
        }

        // Exit together with the supervisor (it restarts us on crashes, but if it is gone there is nobody to stop us).
        const DWORD mainThreadId = GetCurrentThreadId();
        ProcessWaiter::OnProcessTerminate(args.parentPid, [mainThreadId](int) {
            PostThreadMessage(mainThreadId, WM_QUIT, 0, 0);
        });

        FancyZonesApp app(GET_RESOURCE_STRING(IDS_FANCYZONES), NonLocalizable::ModuleKey);
        app.Run();

        // Idle footprint: startup touches many pages (WinRT, WMI, D2D) that are never used again.
        // Hand them back to the OS shortly after start and once a minute; pages needed again are
        // faulted in on demand. Does not reduce committed memory, only the resident working set.
        std::thread([] {
            Sleep(3000);
            for (;;)
            {
                SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
                Sleep(60 * 1000);
            }
        }).detach();
        run_message_loop();
        return 0;
    }

    void WaitForProcessExit(const std::wstring& pidText, DWORD timeoutMs)
    {
        if (pidText.empty())
        {
            return;
        }
        if (HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(std::stoul(pidText))))
        {
            WaitForSingleObject(h, timeoutMs);
            CloseHandle(h);
        }
    }

    int RunSupervisor(HINSTANCE instance, const Args& args)
    {
        if (args.settings)
        {
            // Ask a running instance to open its settings window.
            if (HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, CommonSharedConstants::SETTINGS_OPEN_EVENT))
            {
                SetEvent(ev);
                CloseHandle(ev);
                return 0;
            }
        }

        WaitForProcessExit(args.afterPid, 10000);

        LoggerHelpers::init_logger(L"tidytiles-tray", LogSettings::tidyTilesLoggerName);

        // Single instance. The name differs from PowerToys' on purpose so both can run together.
        HANDLE mutex = CreateMutexW(nullptr, TRUE, CommonSharedConstants::INSTANCE_MUTEX);
        const DWORD mutexError = GetLastError();
        if (mutex == nullptr || mutexError == ERROR_ALREADY_EXISTS || mutexError == ERROR_ACCESS_DENIED)
        {
            // ACCESS_DENIED: an elevated instance owns it and we are not elevated.
            Logger::warn(L"TidyTiles is already running");
            return 0;
        }

        if (PTSettingsHelper::is_using_fallback_location())
        {
            Logger::warn(L"Folder next to the exe is read-only; settings are stored in the fallback location: {}", PTSettingsHelper::get_root_save_folder_location());
        }

        Supervisor::Options options;
        options.openSettingsOnStart = args.settings;
        const bool relaunchNonElevated = Supervisor::Run(instance, options);

        CloseHandle(mutex);

        if (relaunchNonElevated)
        {
            // explorer.exe starts the program with the normal (non-elevated) user token.
            wchar_t exe[MAX_PATH];
            const DWORD len = GetModuleFileNameW(nullptr, exe, MAX_PATH);
            const std::wstring quoted = L"\"" + std::wstring(exe, len) + L"\"";
            ShellExecuteW(nullptr, nullptr, L"explorer.exe", quoted.c_str(), nullptr, SW_SHOWNORMAL);
        }
        return 0;
    }
}

int WINAPI wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int)
{
    const Args args = ParseArgs();
    if (args.core)
    {
        winrt::init_apartment();
        return RunCore(args);
    }

    if (args.editor)
    {
        winrt::init_apartment(winrt::apartment_type::single_threaded);
        LoggerHelpers::init_logger(L"tidytiles-editor", LogSettings::tidyTilesLoggerName);
        return NativeEditor::Run(instance);
    }

    winrt::init_apartment(winrt::apartment_type::single_threaded);
    return RunSupervisor(instance, args);
}
