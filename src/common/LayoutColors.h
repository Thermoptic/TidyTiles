#pragma once
// Per-layout colour overrides, stored in <config>\layout-colors.json as { "<uuid or template type>": paletteIndex }.
#include <filesystem>
#include <string>
#include <common/SettingsAPI/settings_helpers.h>
#include <common/utils/json.h>
#include "LayoutSwatches.h"

inline std::filesystem::path LayoutColorsPath()
{
    return std::filesystem::path(PTSettingsHelper::get_root_save_folder_location()) / L"layout-colors.json";
}

// -1 when the layout has no override
inline int LayoutColorOverride(const std::wstring& key)
{
    try
    {
        auto o = json::from_file(LayoutColorsPath().wstring());
        if (o && o->HasKey(winrt::hstring(key)))
        {
            const int v = static_cast<int>(o->GetNamedNumber(winrt::hstring(key)));
            if (v >= 0 && v < LayoutSwatchCount)
            {
                return v;
            }
        }
    }
    catch (...)
    {
    }
    return -1;
}

// index < 0 removes the override
inline void SetLayoutColorOverride(const std::wstring& key, int index)
{
    try
    {
        auto o = json::from_file(LayoutColorsPath().wstring());
        json::JsonObject obj = o ? *o : json::JsonObject{};
        if (index < 0)
        {
            if (obj.HasKey(winrt::hstring(key))) obj.Remove(winrt::hstring(key));
        }
        else
        {
            obj.SetNamedValue(winrt::hstring(key), json::value(index));
        }
        const std::filesystem::path p = LayoutColorsPath();
        const std::filesystem::path tmp = p.wstring() + L".tmp";
        json::to_file(tmp.wstring(), obj);
        MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    }
    catch (...)
    {
    }
}
