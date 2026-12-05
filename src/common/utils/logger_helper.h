// TidyTiles - simplified from PowerToys (MIT), Copyright (c) Microsoft Corporation.
#pragma once

#include <filesystem>
#include <common/SettingsAPI/settings_helpers.h>
#include "../logger/logger.h"

namespace LoggerHelpers
{
    // Logs go to "<config>\Logs\<name>.log" (daily rotation, 7 days retention).
    inline void init_logger(std::wstring name, std::string loggerName)
    {
        std::filesystem::path logsPath(PTSettingsHelper::get_root_save_folder_location());
        logsPath.append(LogSettings::logPath);
        logsPath.append(name + L".log");
        Logger::init(loggerName, logsPath.wstring(), PTSettingsHelper::get_log_settings_file_location());
    }
}
