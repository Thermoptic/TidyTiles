#pragma once
// Small per-layout extras kept in <config>\layout-meta.json:
//   { "grid-cols": 36, "layouts": { "<uuid or template type>": { "name": "...", "hidden": true } } }
// Templates (focus, columns, ...) cannot really be deleted or renamed in the data files the core reads,
// so "delete" hides them and "rename" is a display name.
#include <filesystem>
#include <string>
#include <vector>
#include <common/SettingsAPI/settings_helpers.h>
#include <common/utils/json.h>

namespace layoutmeta
{
    inline std::filesystem::path Path()
    {
        return std::filesystem::path(PTSettingsHelper::get_root_save_folder_location()) / L"layout-meta.json";
    }

    inline json::JsonObject Load()
    {
        try
        {
            auto o = json::from_file(Path().wstring());
            if (o) return *o;
        }
        catch (...)
        {
        }
        return json::JsonObject{};
    }

    inline void Save(const json::JsonObject& o)
    {
        try
        {
            const std::filesystem::path p = Path();
            const std::filesystem::path tmp = p.wstring() + L".tmp";
            json::to_file(tmp.wstring(), o);
            MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        }
        catch (...)
        {
        }
    }

    inline json::JsonObject Layouts(const json::JsonObject& root)
    {
        try
        {
            if (root.HasKey(L"layouts")) return root.GetNamedObject(L"layouts");
        }
        catch (...)
        {
        }
        return json::JsonObject{};
    }

    inline std::wstring Name(const std::wstring& key)
    {
        try
        {
            auto l = Layouts(Load());
            if (l.HasKey(winrt::hstring(key)))
            {
                auto e = l.GetNamedObject(winrt::hstring(key));
                if (e.HasKey(L"name")) return e.GetNamedString(L"name").c_str();
            }
        }
        catch (...)
        {
        }
        return L"";
    }

    inline bool Hidden(const std::wstring& key)
    {
        try
        {
            auto l = Layouts(Load());
            if (l.HasKey(winrt::hstring(key)))
            {
                auto e = l.GetNamedObject(winrt::hstring(key));
                return e.HasKey(L"hidden") && e.GetNamedBoolean(L"hidden");
            }
        }
        catch (...)
        {
        }
        return false;
    }

    // name empty: remove the custom name; hidden: set/clear the flag. Pass nullptr to leave a field alone.
    inline void Set(const std::wstring& key, const std::wstring* name, const bool* hidden)
    {
        try
        {
            auto root = Load();
            auto layouts = Layouts(root);
            json::JsonObject e;
            if (layouts.HasKey(winrt::hstring(key))) e = layouts.GetNamedObject(winrt::hstring(key));
            if (name)
            {
                if (name->empty()) { if (e.HasKey(L"name")) e.Remove(L"name"); }
                else e.SetNamedValue(L"name", json::value(std::wstring_view(*name)));
            }
            if (hidden)
            {
                if (*hidden) e.SetNamedValue(L"hidden", json::value(true));
                else if (e.HasKey(L"hidden")) e.Remove(L"hidden");
            }
            layouts.SetNamedValue(winrt::hstring(key), e);
            root.SetNamedValue(L"layouts", layouts);
            Save(root);
        }
        catch (...)
        {
        }
    }

    inline void ShowAllTemplates()
    {
        for (const wchar_t* t : { L"focus", L"columns", L"rows", L"grid", L"priority-grid", L"blank" })
        {
            const bool no = false;
            if (Hidden(t)) Set(t, nullptr, &no);
        }
    }

    // User-chosen order of the layout list (keys = uuid or template type). Unknown layouts go last.
    inline std::vector<std::wstring> Order()
    {
        std::vector<std::wstring> out;
        try
        {
            auto root = Load();
            if (root.HasKey(L"order"))
            {
                for (auto v : root.GetNamedArray(L"order")) out.push_back(v.GetString().c_str());
            }
        }
        catch (...)
        {
        }
        return out;
    }

    inline void SetOrder(const std::vector<std::wstring>& keys)
    {
        try
        {
            auto root = Load();
            json::JsonArray a;
            for (const auto& k : keys) a.Append(json::value(std::wstring_view(k)));
            root.SetNamedValue(L"order", a);
            Save(root);
        }
        catch (...)
        {
        }
    }

    // Position and size of the main window ("window": {x,y,w,h,max}), restored on the next start.
    // hasPos is false for the shipped defaults: they only carry a size and the window opens centred.
    struct WindowState { int x = 0, y = 0, w = 0, h = 0; bool maximized = false; bool valid = false; bool hasPos = false; };

    inline WindowState GetWindowState()
    {
        WindowState s;
        try
        {
            auto root = Load();
            if (root.HasKey(L"window"))
            {
                auto o = root.GetNamedObject(L"window");
                if (o.HasKey(L"x") && o.HasKey(L"y"))
                {
                    s.x = static_cast<int>(o.GetNamedNumber(L"x"));
                    s.y = static_cast<int>(o.GetNamedNumber(L"y"));
                    s.hasPos = true;
                }
                s.w = static_cast<int>(o.GetNamedNumber(L"w"));
                s.h = static_cast<int>(o.GetNamedNumber(L"h"));
                s.maximized = o.HasKey(L"max") && o.GetNamedBoolean(L"max");
                s.valid = s.w > 100 && s.h > 100;
            }
        }
        catch (...)
        {
        }
        return s;
    }

    inline void SetWindowState(const WindowState& s)
    {
        try
        {
            auto root = Load();
            json::JsonObject o;
            o.SetNamedValue(L"x", json::value(s.x));
            o.SetNamedValue(L"y", json::value(s.y));
            o.SetNamedValue(L"w", json::value(s.w));
            o.SetNamedValue(L"h", json::value(s.h));
            o.SetNamedValue(L"max", json::value(s.maximized));
            root.SetNamedValue(L"window", o);
            Save(root);
        }
        catch (...)
        {
        }
    }

    // Transparency of the grids shown over the desktop: 0 = solid colour, 100 = invisible. Default 26.
    inline int Opacity()
    {
        try
        {
            auto root = Load();
            if (root.HasKey(L"opacity"))
            {
                const int v = static_cast<int>(root.GetNamedNumber(L"opacity"));
                if (v >= 0 && v <= 100) return v;
            }
        }
        catch (...)
        {
        }
        return 26;
    }

    inline void SetOpacity(int value)
    {
        auto root = Load();
        root.SetNamedValue(L"opacity", json::value(value));
        Save(root);
    }

    // How many lattice columns the edit mode draws across the work area.
    inline int GridCols()
    {
        try
        {
            auto root = Load();
            if (root.HasKey(L"grid-cols"))
            {
                const int v = static_cast<int>(root.GetNamedNumber(L"grid-cols"));
                if (v >= 8 && v <= 96) return v;
            }
        }
        catch (...)
        {
        }
        return 36;
    }

    inline void SetGridCols(int cols)
    {
        auto root = Load();
        root.SetNamedValue(L"grid-cols", json::value(cols));
        Save(root);
    }
}
