// TidyTiles entry point.
// Derived from PowerToys FancyZones (MIT), Copyright (c) Microsoft Corporation.
#include "pch.h"

#include <common/utils/window.h>
#include <common/utils/UnhandledExceptionHandler.h>
#include <common/utils/logger_helper.h>
#include <common/utils/resources.h>
#include <common/interop/shared_constants.h>

#include <core/FancyZones.h>
#include <core/FancyZonesWinHookEventIDs.h>
#include <core/ModuleConstants.h>

#include "FancyZonesApp.h"

int WINAPI wWinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int)
{
    winrt::init_apartment();
    LoggerHelpers::init_logger(L"tidytiles", LogSettings::tidyTilesLoggerName);

    InitUnhandledExceptionHandler();

    // Single instance. The name differs from PowerToys' on purpose so both can run together.
    HANDLE mutex = CreateMutexW(nullptr, TRUE, CommonSharedConstants::INSTANCE_MUTEX);
    if (mutex == nullptr || GetLastError() == ERROR_ALREADY_EXISTS)
    {
        Logger::warn(L"TidyTiles is already running");
        return 0;
    }

    if (!SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS))
    {
        Logger::warn(L"Failed to set process priority");
    }

    if (PTSettingsHelper::is_using_fallback_location())
    {
        Logger::warn(L"Folder next to the exe is read-only; settings are stored in the fallback location: {}", PTSettingsHelper::get_root_save_folder_location());
    }

    FancyZonesApp app(GET_RESOURCE_STRING(IDS_FANCYZONES), NonLocalizable::ModuleKey);
    app.Run();

    run_message_loop();

    CloseHandle(mutex);
    return 0;
}
