// TidyTiles - portable settings location.
// Derived from PowerToys (MIT), Copyright (c) Microsoft Corporation.
#include "pch.h"
#include "settings_helpers.h"

namespace PTSettingsHelper
{
    constexpr inline const wchar_t* settings_filename = L"\\settings.json";

    namespace
    {
        bool g_fallback = false;

        bool is_writable_dir(const std::filesystem::path& dir)
        {
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            if (!std::filesystem::is_directory(dir, ec))
            {
                return false;
            }
            const auto probe = dir / L".write_test";
            HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
            if (h == INVALID_HANDLE_VALUE)
            {
                return false;
            }
            CloseHandle(h);
            return true;
        }

        std::wstring resolve_root()
        {
            wchar_t exe[MAX_PATH];
            DWORD len = GetModuleFileNameW(nullptr, exe, MAX_PATH);
            std::filesystem::path portable = std::filesystem::path(std::wstring(exe, len)).parent_path() / L"config";
            if (is_writable_dir(portable))
            {
                return portable.wstring();
            }

            g_fallback = true;
            PWSTR local_app_path = nullptr;
            std::filesystem::path fallback;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app_path)))
            {
                fallback = std::filesystem::path(local_app_path) / L"TidyTiles";
                CoTaskMemFree(local_app_path);
            }
            else
            {
                fallback = std::filesystem::temp_directory_path() / L"TidyTiles";
            }
            std::error_code ec;
            std::filesystem::create_directories(fallback, ec);
            return fallback.wstring();
        }
    }

    std::wstring get_root_save_folder_location()
    {
        static const std::wstring root = resolve_root();
        return root;
    }

    bool is_using_fallback_location()
    {
        get_root_save_folder_location();
        return g_fallback;
    }

    std::wstring get_module_save_folder_location(std::wstring_view)
    {
        return get_root_save_folder_location();
    }

    std::wstring get_module_save_file_location(std::wstring_view module_key)
    {
        return get_module_save_folder_location(module_key) + settings_filename;
    }

    std::wstring get_powertoys_general_save_file_location()
    {
        return get_root_save_folder_location() + settings_filename;
    }

    void save_module_settings(std::wstring_view module_key, json::JsonObject& settings)
    {
        json::to_file(get_module_save_file_location(module_key), settings);
    }

    json::JsonObject load_module_settings(std::wstring_view module_key)
    {
        auto saved_settings = json::from_file(get_module_save_file_location(module_key));
        return saved_settings.has_value() ? std::move(*saved_settings) : json::JsonObject{};
    }

    void save_general_settings(const json::JsonObject& settings)
    {
        json::to_file(get_powertoys_general_save_file_location(), settings);
    }

    json::JsonObject load_general_settings()
    {
        auto saved_settings = json::from_file(get_powertoys_general_save_file_location());
        return saved_settings.has_value() ? std::move(*saved_settings) : json::JsonObject{};
    }

    std::wstring get_log_settings_file_location()
    {
        return (std::filesystem::path(get_root_save_folder_location()) / log_settings_filename).wstring();
    }
}
