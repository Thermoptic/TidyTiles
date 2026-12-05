// TidyTiles - portable settings location.
// Derived from PowerToys (MIT), Copyright (c) Microsoft Corporation.
#pragma once
#include <string>
#include <Shlobj.h>

#include "../utils/json.h"

namespace PTSettingsHelper
{
    constexpr inline const wchar_t* log_settings_filename = L"log_settings.json";

    // Root of all persistent data: "<folder of the exe>\config".
    // Falls back to "%LOCALAPPDATA%\TidyTiles" when that folder is not writable.
    std::wstring get_root_save_folder_location();

    // True when the portable folder next to the exe could not be used.
    bool is_using_fallback_location();

    // All files live flat in the root folder. The key is kept for API compatibility.
    std::wstring get_module_save_folder_location(std::wstring_view module_key);
    std::wstring get_module_save_file_location(std::wstring_view module_key);
    std::wstring get_powertoys_general_save_file_location();

    void save_module_settings(std::wstring_view module_key, json::JsonObject& settings);
    json::JsonObject load_module_settings(std::wstring_view module_key);
    void save_general_settings(const json::JsonObject& settings);
    json::JsonObject load_general_settings();
    std::wstring get_log_settings_file_location();
}
