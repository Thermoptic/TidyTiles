// TidyTiles - trimmed from PowerToys (MIT), Copyright (c) Microsoft Corporation.
#pragma once
#include <string>

struct LogSettings
{
    // Not localizable
    inline const static std::wstring defaultLogLevel = L"warn"; // low overhead by default; override in log_settings.json
    inline const static std::wstring logLevelOption = L"logLevel";
    inline const static std::wstring logPath = L"Logs\\";
    inline const static std::string tidyTilesLoggerName = "tidytiles";
    inline const static int retention = 7; // days
    std::wstring logLevel;
    LogSettings();
};

// Get log settings from file. File with default options is created if it does not exist
LogSettings get_log_settings(std::wstring_view file_name);
