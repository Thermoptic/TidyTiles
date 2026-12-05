// Native layout editor. See NativeEditor.h.
//
// Data flow (same contract as the WPF editor, see ARCHITECTURE.md):
//   in : <config>\editor-parameters.json (monitors, written by the core before launching us)
//        <config>\applied-layouts.json, <config>\custom-layouts.json
//   out: the same two files; the core reloads them through its FileWatcher.
#include "pch.h"
#include "NativeEditor.h"

#include <commctrl.h>
#include <windowsx.h>
#include <objidl.h>
using std::min;
using std::max;
#include <gdiplus.h>
#include <wil/resource.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <vector>

#include <common/utils/json.h>
#include <common/utils/EventWaiter.h>
#include <common/interop/shared_constants.h>
#include <common/logger/logger.h>
#include <core/LayoutConfigurator.h>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "gdiplus.lib")

namespace
{
    using winrt::Windows::Data::Json::IJsonValue;
    constexpr wchar_t kClass[] = L"TidyTiles_NativeEditor";
    constexpr wchar_t kNullGuid[] = L"{00000000-0000-0000-0000-000000000000}";

    // ---------------------------------------------------------------------------------------------
    // Model
    // ---------------------------------------------------------------------------------------------

    struct Monitor
    {
        std::wstring name, instance, serial, desktop;
        int number = 0;
        int left = 0, top = 0, width = 1920, height = 1080;
        bool selected = false;
    };

    struct Entry
    {
        std::wstring title;
        std::wstring uuid;  // template: null guid
        std::wstring type;  // "focus", "columns", ... or "custom"
        bool custom = false;
        bool isGrid = false;
        // template parameters / defaults
        int zoneCount = 3;
        bool showSpacing = true;
        int spacing = 16;
        int sensitivity = 20;
        // custom grid
        int rows = 0, cols = 0;
        std::vector<int> rowPct, colPct;       // sum = 10000
        std::vector<std::vector<int>> cellMap; // rows x cols of zone indices
        // custom canvas
        int refW = 0, refH = 0;
        std::vector<RECT> canvasZones;
    };

    struct State
    {
        HWND window = nullptr;
        HFONT font = nullptr;
        HFONT titleFont = nullptr;
        int dpi = 96;
        bool spanAcrossMonitors = false;
        DWORD parentPid = 0;

        std::vector<Monitor> monitors;
        std::vector<Entry> entries;
        int currentMonitor = 0;
        int selectedEntry = -1;
        std::wstring appliedUuid, appliedType; // for the current monitor
        int appliedZones = 3, appliedSpacing = 16;
        bool appliedShowSpacing = true;
        float scale = 1.0f;

        std::wstring statusText;
        int scroll = 0;       // vertical scroll of the tile grid, px
        int hover = -1;       // hovered hit target id (see Hit)

        // divider dragging
        RECT monitorRect{};  // preview rect of the monitor in client coordinates
        int dragKind = 0;    // 0 none, 1 column divider, 2 row divider
        int dragIndex = 0;   // divider i sits between track i and i+1
        std::vector<int> dragPct;
        EventWaiter exitWaiter;
    } g;

    enum ControlId
    {
        ID_MONITOR = 2001, ID_LIST, ID_ZONES, ID_SPACING_CHECK, ID_SPACING, ID_APPLY, ID_NEW, ID_RENAME, ID_DELETE,
    };

    int S(int v)
    {
        return MulDiv(v, g.dpi, 96);
    }

    std::filesystem::path Cfg(const wchar_t* file)
    {
        return std::filesystem::path(PTSettingsHelper::get_root_save_folder_location()) / file;
    }

    // ---------------------------------------------------------------------------------------------
    // JSON helpers
    // ---------------------------------------------------------------------------------------------

    json::JsonObject LoadObject(const std::filesystem::path& p)
    {
        auto o = json::from_file(p.wstring());
        return o ? *o : json::JsonObject{};
    }

    // Write via temp file + rename so the core never reads a half-written file.
    void SaveObject(const std::filesystem::path& p, const json::JsonObject& o)
    {
        const std::filesystem::path tmp = p.wstring() + L".tmp";
        json::to_file(tmp.wstring(), o);
        if (!MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            Logger::error(L"Failed to replace {}", p.wstring());
        }
    }

    std::wstring Str(const json::JsonObject& o, const wchar_t* key, const wchar_t* def = L"")
    {
        try
        {
            if (o.HasKey(key))
            {
                return o.GetNamedString(key).c_str();
            }
        }
        catch (...)
        {
        }
        return def;
    }

    int Num(const json::JsonObject& o, const wchar_t* key, int def = 0)
    {
        try
        {
            if (o.HasKey(key))
            {
                return static_cast<int>(o.GetNamedNumber(key));
            }
        }
        catch (...)
        {
        }
        return def;
    }

    bool Bool(const json::JsonObject& o, const wchar_t* key, bool def)
    {
        try
        {
            if (o.HasKey(key))
            {
                return o.GetNamedBoolean(key);
            }
        }
        catch (...)
        {
        }
        return def;
    }

    std::wstring NewGuid()
    {
        GUID id;
        CoCreateGuid(&id);
        wchar_t buf[64];
        StringFromGUID2(id, buf, 64);
        std::wstring s = buf;
        for (auto& c : s)
        {
            c = static_cast<wchar_t>(towupper(c));
        }
        return s;
    }

    // ---------------------------------------------------------------------------------------------
    // Loading
    // ---------------------------------------------------------------------------------------------

    void LoadMonitors()
    {
        g.monitors.clear();
        auto params = LoadObject(Cfg(L"editor-parameters.json"));
        g.parentPid = static_cast<DWORD>(Num(params, L"process-id", 0));
        g.spanAcrossMonitors = Bool(params, L"span-zones-across-monitors", false);
        try
        {
            if (params.HasKey(L"monitors"))
            {
                for (auto v : params.GetNamedArray(L"monitors"))
                {
                    auto m = v.GetObjectW();
                    Monitor mon;
                    mon.name = Str(m, L"monitor");
                    mon.instance = Str(m, L"monitor-instance-id");
                    mon.serial = Str(m, L"monitor-serial-number");
                    mon.desktop = Str(m, L"virtual-desktop");
                    mon.number = Num(m, L"monitor-number");
                    mon.left = Num(m, L"left-coordinate");
                    mon.top = Num(m, L"top-coordinate");
                    mon.width = Num(m, L"work-area-width", 1920);
                    mon.height = Num(m, L"work-area-height", 1080);
                    mon.selected = Bool(m, L"is-selected", false);
                    g.monitors.push_back(mon);
                }
            }
        }
        catch (...)
        {
            Logger::error(L"Failed to parse editor-parameters.json");
        }
        if (g.monitors.empty())
        {
            Monitor fallback;
            fallback.name = L"Unknown";
            fallback.number = 1;
            fallback.desktop = kNullGuid;
            g.monitors.push_back(fallback);
        }
        g.currentMonitor = 0;
        for (size_t i = 0; i < g.monitors.size(); ++i)
        {
            if (g.monitors[i].selected)
            {
                g.currentMonitor = static_cast<int>(i);
            }
        }
    }

    void LoadEntries()
    {
        g.entries.clear();
        static const struct { const wchar_t* title; const wchar_t* type; } templates[] = {
            { L"Template: Focus", L"focus" },
            { L"Template: Columns", L"columns" },
            { L"Template: Rows", L"rows" },
            { L"Template: Grid", L"grid" },
            { L"Template: Priority grid", L"priority-grid" },
            { L"Template: No zones", L"blank" },
        };
        auto tpl = LoadObject(Cfg(L"layout-templates.json"));
        for (const auto& t : templates)
        {
            Entry e;
            e.title = t.title;
            e.type = t.type;
            e.uuid = kNullGuid;
            try
            {
                if (tpl.HasKey(L"layout-templates"))
                {
                    for (auto v : tpl.GetNamedArray(L"layout-templates"))
                    {
                        auto o = v.GetObjectW();
                        if (Str(o, L"type") == t.type)
                        {
                            e.zoneCount = Num(o, L"zone-count", 3);
                            e.showSpacing = Bool(o, L"show-spacing", true);
                            e.spacing = Num(o, L"spacing", 16);
                            e.sensitivity = Num(o, L"sensitivity-radius", 20);
                        }
                    }
                }
            }
            catch (...)
            {
            }
            g.entries.push_back(e);
        }

        auto custom = LoadObject(Cfg(L"custom-layouts.json"));
        try
        {
            if (custom.HasKey(L"custom-layouts"))
            {
                for (auto v : custom.GetNamedArray(L"custom-layouts"))
                {
                    auto o = v.GetObjectW();
                    auto info = o.GetNamedObject(L"info");
                    Entry e;
                    e.custom = true;
                    e.type = L"custom";
                    e.uuid = Str(o, L"uuid");
                    e.title = L"Custom: " + Str(o, L"name", L"(unnamed)");
                    e.sensitivity = Num(info, L"sensitivity-radius", 20);
                    if (Str(o, L"type") == L"grid")
                    {
                        e.isGrid = true;
                        e.rows = Num(info, L"rows");
                        e.cols = Num(info, L"columns");
                        e.showSpacing = Bool(info, L"show-spacing", true);
                        e.spacing = Num(info, L"spacing", 16);
                        for (auto p : info.GetNamedArray(L"rows-percentage")) e.rowPct.push_back(static_cast<int>(p.GetNumber()));
                        for (auto p : info.GetNamedArray(L"columns-percentage")) e.colPct.push_back(static_cast<int>(p.GetNumber()));
                        for (auto row : info.GetNamedArray(L"cell-child-map"))
                        {
                            std::vector<int> r;
                            for (auto c : row.GetArray()) r.push_back(static_cast<int>(c.GetNumber()));
                            e.cellMap.push_back(std::move(r));
                        }
                        if (e.rowPct.size() != static_cast<size_t>(e.rows) || e.colPct.size() != static_cast<size_t>(e.cols) || e.cellMap.size() != static_cast<size_t>(e.rows))
                        {
                            continue; // malformed
                        }
                    }
                    else
                    {
                        e.refW = Num(info, L"ref-width", 1);
                        e.refH = Num(info, L"ref-height", 1);
                        for (auto z : info.GetNamedArray(L"zones"))
                        {
                            auto zo = z.GetObjectW();
                            const int x = Num(zo, L"X"), y = Num(zo, L"Y");
                            e.canvasZones.push_back(RECT{ x, y, x + Num(zo, L"width"), y + Num(zo, L"height") });
                        }
                    }
                    g.entries.push_back(std::move(e));
                }
            }
        }
        catch (...)
        {
            Logger::error(L"Failed to parse custom-layouts.json");
        }
    }

    bool SameDevice(const json::JsonObject& dev, const Monitor& m)
    {
        return Str(dev, L"monitor") == m.name && Str(dev, L"monitor-instance") == m.instance &&
               Num(dev, L"monitor-number") == m.number && Str(dev, L"virtual-desktop") == m.desktop;
    }

    void LoadApplied()
    {
        g.appliedUuid.clear();
        g.appliedType.clear();
        auto applied = LoadObject(Cfg(L"applied-layouts.json"));
        try
        {
            if (applied.HasKey(L"applied-layouts"))
            {
                for (auto v : applied.GetNamedArray(L"applied-layouts"))
                {
                    auto o = v.GetObjectW();
                    if (SameDevice(o.GetNamedObject(L"device"), g.monitors[g.currentMonitor]))
                    {
                        auto al = o.GetNamedObject(L"applied-layout");
                        g.appliedUuid = Str(al, L"uuid");
                        g.appliedType = Str(al, L"type");
                        g.appliedZones = Num(al, L"zone-count", 3);
                        g.appliedSpacing = Num(al, L"spacing", 16);
                        g.appliedShowSpacing = Bool(al, L"show-spacing", true);
                    }
                }
            }
        }
        catch (...)
        {
        }
    }

    // ---------------------------------------------------------------------------------------------
    // Geometry (preview)
    // ---------------------------------------------------------------------------------------------

    std::vector<RECT> TrackBounds(const std::vector<int>& pct, int total)
    {
        std::vector<RECT> r;
        int acc = 0;
        for (int p : pct)
        {
            const int a = static_cast<int>(std::llround(static_cast<double>(acc) * total / 10000.0));
            acc += p;
            const int b = static_cast<int>(std::llround(static_cast<double>(acc) * total / 10000.0));
            r.push_back(RECT{ a, 0, b, 0 });
        }
        return r;
    }

    // Zone rectangles of an entry in work-area pixel coordinates (0,0 = top-left).
    std::vector<RECT> ZoneRects(const Entry& e, int W, int H, int spacing, bool useDragPct = false)
    {
        std::vector<RECT> out;
        if (!e.custom)
        {
            if (e.type == L"blank")
            {
                return out;
            }
            FancyZonesUtils::Rect area(RECT{ 0, 0, W, H });
            ZonesMap zones;
            if (e.type == L"focus") zones = LayoutConfigurator::Focus(area, e.zoneCount);
            else if (e.type == L"columns") zones = LayoutConfigurator::Columns(area, e.zoneCount, spacing);
            else if (e.type == L"rows") zones = LayoutConfigurator::Rows(area, e.zoneCount, spacing);
            else if (e.type == L"grid") zones = LayoutConfigurator::Grid(area, e.zoneCount, spacing);
            else zones = LayoutConfigurator::PriorityGrid(area, e.zoneCount, spacing);
            for (const auto& [id, zone] : zones)
            {
                out.push_back(zone.GetZoneRect());
            }
            return out;
        }

        if (!e.isGrid)
        {
            for (const auto& z : e.canvasZones)
            {
                out.push_back(RECT{ z.left * W / e.refW, z.top * H / e.refH, z.right * W / e.refW, z.bottom * H / e.refH });
            }
            return out;
        }

        auto cols = TrackBounds((useDragPct && g.dragKind == 1) ? g.dragPct : e.colPct, W);
        auto rows = TrackBounds((useDragPct && g.dragKind == 2) ? g.dragPct : e.rowPct, H);
        int maxIndex = -1;
        for (const auto& row : e.cellMap) for (int v : row) maxIndex = std::max(maxIndex, v);
        const int half = spacing / 2;
        for (int idx = 0; idx <= maxIndex; ++idx)
        {
            int r0 = INT_MAX, r1 = -1, c0 = INT_MAX, c1 = -1;
            for (int r = 0; r < e.rows; ++r)
                for (int c = 0; c < e.cols; ++c)
                    if (e.cellMap[r][c] == idx)
                    {
                        r0 = std::min(r0, r); r1 = std::max(r1, r);
                        c0 = std::min(c0, c); c1 = std::max(c1, c);
                    }
            if (r1 < 0)
            {
                continue;
            }
            out.push_back(RECT{ cols[c0].left + half, rows[r0].left + half, cols[c1].right - half, rows[r1].right - half });
        }
        return out;
    }

    int CurrentSpacing(const Entry& e)
    {
        if (e.custom)
        {
            return e.showSpacing ? e.spacing : 0;
        }
        return e.showSpacing ? e.spacing : 0;
    }

    // ---------------------------------------------------------------------------------------------
    // Persisting
    // ---------------------------------------------------------------------------------------------

    void SetStatus(const std::wstring& text)
    {
        g.statusText = text;
        if (g.window)
        {
            InvalidateRect(g.window, nullptr, FALSE);
        }
    }

    void ApplyToMonitor()
    {
        if (g.selectedEntry < 0)
        {
            return;
        }
        Entry& e = g.entries[g.selectedEntry];
        const Monitor& m = g.monitors[g.currentMonitor];

        int zoneCount = e.zoneCount;
        int spacing = e.spacing;
        bool showSpacing = e.showSpacing;
        if (!e.custom)
        {
            showSpacing = e.spacing > 0;
        }
        else
        {
            zoneCount = static_cast<int>(ZoneRects(e, 1000, 1000, 0).size());
        }

        json::JsonObject layout;
        layout.SetNamedValue(L"uuid", json::value(std::wstring_view(e.uuid)));
        layout.SetNamedValue(L"type", json::value(std::wstring_view(e.type)));
        layout.SetNamedValue(L"show-spacing", json::value(showSpacing));
        layout.SetNamedValue(L"spacing", json::value(spacing));
        layout.SetNamedValue(L"zone-count", json::value(zoneCount));
        layout.SetNamedValue(L"sensitivity-radius", json::value(e.sensitivity));

        auto root = LoadObject(Cfg(L"applied-layouts.json"));
        json::JsonArray list = root.HasKey(L"applied-layouts") ? root.GetNamedArray(L"applied-layouts") : json::JsonArray{};
        bool found = false;
        for (uint32_t i = 0; i < list.Size(); ++i)
        {
            auto o = list.GetObjectAt(i);
            if (SameDevice(o.GetNamedObject(L"device"), m))
            {
                o.SetNamedValue(L"applied-layout", layout);
                found = true;
            }
        }
        if (!found)
        {
            json::JsonObject dev;
            dev.SetNamedValue(L"monitor", json::value(std::wstring_view(m.name)));
            dev.SetNamedValue(L"monitor-instance", json::value(std::wstring_view(m.instance)));
            dev.SetNamedValue(L"serial-number", json::value(std::wstring_view(m.serial)));
            dev.SetNamedValue(L"monitor-number", json::value(m.number));
            dev.SetNamedValue(L"virtual-desktop", json::value(std::wstring_view(m.desktop)));
            json::JsonObject entry;
            entry.SetNamedValue(L"device", dev);
            entry.SetNamedValue(L"applied-layout", layout);
            list.Append(entry);
        }
        root.SetNamedValue(L"applied-layouts", list);
        SaveObject(Cfg(L"applied-layouts.json"), root);
        SetStatus(L"Applied \"" + e.title + L"\" to monitor " + std::to_wstring(m.number) + L".");
    }

    // Edits one custom layout's JSON in place; `edit` receives the layout object.
    bool EditCustom(const std::wstring& uuid, const std::function<bool(json::JsonObject&)>& edit)
    {
        auto root = LoadObject(Cfg(L"custom-layouts.json"));
        json::JsonArray list = root.HasKey(L"custom-layouts") ? root.GetNamedArray(L"custom-layouts") : json::JsonArray{};
        for (uint32_t i = 0; i < list.Size(); ++i)
        {
            auto o = list.GetObjectAt(i);
            if (Str(o, L"uuid") == uuid)
            {
                if (!edit(o))
                {
                    return false;
                }
                root.SetNamedValue(L"custom-layouts", list);
                SaveObject(Cfg(L"custom-layouts.json"), root);
                return true;
            }
        }
        return false;
    }

    json::JsonArray PctArray(const std::vector<int>& v)
    {
        json::JsonArray a;
        for (int x : v) a.Append(json::value(x));
        return a;
    }

    std::vector<int> EvenPercentages(int n)
    {
        std::vector<int> p(n, 10000 / n);
        p.back() += 10000 - (10000 / n) * n;
        return p;
    }

    void CreateGrid(const std::wstring& name, int rows, int cols)
    {
        json::JsonArray map;
        for (int r = 0; r < rows; ++r)
        {
            json::JsonArray row;
            for (int c = 0; c < cols; ++c) row.Append(json::value(r * cols + c));
            map.Append(row);
        }
        json::JsonObject info;
        info.SetNamedValue(L"rows", json::value(rows));
        info.SetNamedValue(L"columns", json::value(cols));
        info.SetNamedValue(L"rows-percentage", PctArray(EvenPercentages(rows)));
        info.SetNamedValue(L"columns-percentage", PctArray(EvenPercentages(cols)));
        info.SetNamedValue(L"cell-child-map", map);
        info.SetNamedValue(L"show-spacing", json::value(true));
        info.SetNamedValue(L"spacing", json::value(16));
        info.SetNamedValue(L"sensitivity-radius", json::value(20));

        json::JsonObject layout;
        layout.SetNamedValue(L"uuid", json::value(std::wstring_view(NewGuid())));
        layout.SetNamedValue(L"name", json::value(std::wstring_view(name)));
        layout.SetNamedValue(L"type", json::value(L"grid"));
        layout.SetNamedValue(L"info", info);

        auto root = LoadObject(Cfg(L"custom-layouts.json"));
        json::JsonArray list = root.HasKey(L"custom-layouts") ? root.GetNamedArray(L"custom-layouts") : json::JsonArray{};
        list.Append(layout);
        root.SetNamedValue(L"custom-layouts", list);
        SaveObject(Cfg(L"custom-layouts.json"), root);
    }

    void DeleteCustom(const std::wstring& uuid)
    {
        auto root = LoadObject(Cfg(L"custom-layouts.json"));
        json::JsonArray list = root.HasKey(L"custom-layouts") ? root.GetNamedArray(L"custom-layouts") : json::JsonArray{};
        for (uint32_t i = 0; i < list.Size(); ++i)
        {
            if (Str(list.GetObjectAt(i), L"uuid") == uuid)
            {
                list.RemoveAt(i);
                break;
            }
        }
        root.SetNamedValue(L"custom-layouts", list);
        SaveObject(Cfg(L"custom-layouts.json"), root);
    }

    // ---------------------------------------------------------------------------------------------
    // Small modal prompt (labels + edit boxes)
    // ---------------------------------------------------------------------------------------------

    struct Field
    {
        const wchar_t* label;
        std::wstring value;
        bool numeric = false;
    };

    struct PromptState
    {
        std::vector<Field>* fields = nullptr;
        std::vector<HWND> edits;
        bool ok = false;
        bool done = false;
    };

    LRESULT CALLBACK PromptProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        auto* st = reinterpret_cast<PromptState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_COMMAND && st)
        {
            if (LOWORD(wp) == IDOK)
            {
                for (size_t i = 0; i < st->edits.size(); ++i)
                {
                    wchar_t t[128] = {};
                    GetWindowTextW(st->edits[i], t, 128);
                    (*st->fields)[i].value = t;
                }
                st->ok = true;
                st->done = true;
            }
            else if (LOWORD(wp) == IDCANCEL)
            {
                st->done = true;
            }
            return 0;
        }
        if (msg == WM_CLOSE && st)
        {
            st->done = true;
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    bool Prompt(HWND owner, const wchar_t* title, std::vector<Field>& fields)
    {
        static bool registered = false;
        if (!registered)
        {
            WNDCLASSW wc{};
            wc.lpfnWndProc = PromptProc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
            wc.lpszClassName = L"TidyTiles_Prompt";
            RegisterClassW(&wc);
            registered = true;
        }
        PromptState st;
        st.fields = &fields;
        const int rowH = S(32);
        const int w = S(360), h = S(20) + static_cast<int>(fields.size()) * rowH + S(70);
        RECT orc;
        GetWindowRect(owner, &orc);
        HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"TidyTiles_Prompt", title, WS_POPUP | WS_CAPTION | WS_SYSMENU,
                                   (orc.left + orc.right - w) / 2, (orc.top + orc.bottom - h) / 2, w, h, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!dlg)
        {
            Logger::error(L"Could not create the input dialog (error {})", GetLastError());
            return false;
        }
        SetWindowLongPtrW(dlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&st));
        int y = S(14);
        for (auto& f : fields)
        {
            HWND l = CreateWindowExW(0, L"STATIC", f.label, WS_CHILD | WS_VISIBLE, S(14), y + S(3), S(120), S(20), dlg, nullptr, nullptr, nullptr);
            HWND e = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", f.value.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | (f.numeric ? ES_NUMBER : 0),
                                     S(140), y, S(200), S(24), dlg, nullptr, nullptr, nullptr);
            SendMessageW(l, WM_SETFONT, reinterpret_cast<WPARAM>(g.font), TRUE);
            SendMessageW(e, WM_SETFONT, reinterpret_cast<WPARAM>(g.font), TRUE);
            st.edits.push_back(e);
            y += rowH;
        }
        HWND ok = CreateWindowExW(0, L"BUTTON", L"OK", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, S(150), y + S(8), S(90), S(28), dlg, reinterpret_cast<HMENU>(IDOK), nullptr, nullptr);
        HWND cancel = CreateWindowExW(0, L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, S(250), y + S(8), S(90), S(28), dlg, reinterpret_cast<HMENU>(IDCANCEL), nullptr, nullptr);
        SendMessageW(ok, WM_SETFONT, reinterpret_cast<WPARAM>(g.font), TRUE);
        SendMessageW(cancel, WM_SETFONT, reinterpret_cast<WPARAM>(g.font), TRUE);

        EnableWindow(owner, FALSE);
        ShowWindow(dlg, SW_SHOW);
        SetFocus(st.edits.empty() ? dlg : st.edits[0]);
        SendMessageW(st.edits[0], EM_SETSEL, 0, -1);
        MSG msg;
        while (!st.done && GetMessageW(&msg, nullptr, 0, 0) > 0)
        {
            if (!IsDialogMessageW(dlg, &msg))
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        EnableWindow(owner, TRUE);
        DestroyWindow(dlg);
        SetForegroundWindow(owner);
        return st.ok;
    }

    // ---------------------------------------------------------------------------------------------
    // UI: "Pastel Tiles" design. Everything is drawn with GDI+ in a 880 x 560 logical-pixel space
    // (scaled by the window DPI); there are no child controls. Hit targets are plain rectangles.
    // ---------------------------------------------------------------------------------------------

    namespace gp = Gdiplus;

    constexpr int kTileW = 161, kTileH = 138, kGap = 14;
    constexpr int kGridX = 36, kGridY = 100, kGridR = 548, kGridB = 490;
    constexpr int kLogicalW = 880, kLogicalH = 560;

    enum Hit
    {
        H_NONE = -1,
        H_TILE = 0,        // 0..999
        H_MON = 1000,      // 1000..1099
        H_ZMINUS = 1100, H_ZPLUS, H_SMINUS, H_SPLUS, H_RENAME, H_DELETE, H_APPLY, H_NEW,
    };

    RECT Rc(int x, int y, int w, int h)
    {
        return RECT{ x, y, x + w, y + h };
    }

    bool In(const RECT& r, POINT p)
    {
        return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom;
    }

    RECT TileRect(int i)
    {
        return Rc(kGridX + (i % 3) * (kTileW + kGap), kGridY + (i / 3) * (kTileH + kGap) - g.scroll, kTileW, kTileH);
    }

    int MaxScroll()
    {
        const int rows = (static_cast<int>(g.entries.size()) + 2) / 3;
        return std::max(0, rows * (kTileH + kGap) - kGap - (kGridB - kGridY));
    }

    RECT PanelRect() { return Rc(576, 32, 268, 496); }
    RECT SegmentRect(int k)
    {
        const int n = static_cast<int>(std::min<size_t>(g.monitors.size(), 4));
        const int w = (224 - 8) / n;
        return Rc(598 + 4 + k * w, 120, w, 32);
    }
    RECT PreviewRect() { return Rc(598, 168, 224, 120); }
    RECT StepRect(int row, bool plus) { return Rc(plus ? 788 : 710, 300 + row * 42, 34, 34); }
    RECT RenameRect() { return Rc(598, 388, 108, 40); }
    RECT DeleteRect() { return Rc(714, 388, 108, 40); }
    RECT ApplyRect() { return Rc(598, 454, 224, 52); }
    RECT NewRect() { return Rc(36, 498, 120, 40); }

    bool HasSel() { return g.selectedEntry >= 0 && g.selectedEntry < static_cast<int>(g.entries.size()); }
    bool IsTemplate() { return HasSel() && !g.entries[g.selectedEntry].custom; }
    bool CanCount() { return IsTemplate() && g.entries[g.selectedEntry].type != L"blank"; }
    bool CanSpace() { return IsTemplate() && g.entries[g.selectedEntry].type != L"blank" && g.entries[g.selectedEntry].type != L"focus"; }
    bool CanEdit() { return HasSel() && g.entries[g.selectedEntry].custom; }

    std::wstring DisplayName(const Entry& e)
    {
        const size_t skip = e.custom ? wcslen(L"Custom: ") : wcslen(L"Template: ");
        return e.title.size() > skip ? e.title.substr(skip) : e.title;
    }

    bool IsApplied(const Entry& e)
    {
        return e.uuid == g.appliedUuid && (e.custom ? g.appliedType == L"custom" : e.type == g.appliedType);
    }

    // The template matching what is applied to this monitor shows the applied zone count/spacing.
    void SyncTemplateFromApplied()
    {
        for (auto& e : g.entries)
        {
            if (!e.custom && e.type == g.appliedType && !g.appliedType.empty())
            {
                e.zoneCount = g.appliedZones;
                e.spacing = g.appliedSpacing;
                e.showSpacing = g.appliedShowSpacing;
            }
        }
    }

    // ---- GDI+ helpers ------------------------------------------------------------------------------

    void RRPath(gp::GraphicsPath& p, float x, float y, float w, float h, float r)
    {
        float d = std::min({ r * 2, w, h });
        if (d <= 0.5f)
        {
            p.AddRectangle(gp::RectF(x, y, w, h));
            return;
        }
        p.AddArc(x, y, d, d, 180, 90);
        p.AddArc(x + w - d, y, d, d, 270, 90);
        p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
        p.AddArc(x, y + h - d, d, d, 90, 90);
        p.CloseFigure();
    }

    void FillRR(gp::Graphics& G, float x, float y, float w, float h, float r, gp::Color c)
    {
        gp::GraphicsPath p;
        RRPath(p, x, y, w, h, r);
        gp::SolidBrush b(c);
        G.FillPath(&b, &p);
    }

    void FillRR(gp::Graphics& G, const RECT& rc, float r, gp::Color c)
    {
        FillRR(G, static_cast<float>(rc.left), static_cast<float>(rc.top), static_cast<float>(rc.right - rc.left), static_cast<float>(rc.bottom - rc.top), r, c);
    }

    void StrokeRR(gp::Graphics& G, const RECT& rc, float r, gp::Color c, float width)
    {
        gp::GraphicsPath p;
        const float h = width / 2;
        RRPath(p, rc.left + h, rc.top + h, static_cast<float>(rc.right - rc.left) - width, static_cast<float>(rc.bottom - rc.top) - width, r);
        gp::Pen pen(c, width);
        G.DrawPath(&pen, &p);
    }

    // Cheap soft shadow: a few translucent rounded rects growing outwards.
    void Shadow(gp::Graphics& G, const RECT& rc, float r, int strength, int offsetY)
    {
        for (int i = 10; i >= 1; --i)
        {
            FillRR(G, static_cast<float>(rc.left - i), static_cast<float>(rc.top - i + offsetY), static_cast<float>(rc.right - rc.left + i * 2), static_cast<float>(rc.bottom - rc.top + i * 2), r + i, gp::Color(static_cast<BYTE>(std::max(1, strength / 8)), 0, 0, 0));
        }
    }

    void Text(gp::Graphics& G, const std::wstring& s, float size, bool bold, gp::Color c, float x, float y, float w, float h,
              gp::StringAlignment ha = gp::StringAlignmentNear, gp::StringAlignment va = gp::StringAlignmentCenter)
    {
        gp::Font font(L"Segoe UI", size, bold ? gp::FontStyleBold : gp::FontStyleRegular, gp::UnitPixel);
        gp::StringFormat fmt(gp::StringFormatFlagsNoWrap);
        fmt.SetAlignment(ha);
        fmt.SetLineAlignment(va);
        fmt.SetTrimming(gp::StringTrimmingEllipsisCharacter);
        gp::SolidBrush b(c);
        G.DrawString(s.c_str(), -1, &font, gp::RectF(x, y, w, h), &fmt, &b);
    }

    void Text(gp::Graphics& G, const std::wstring& s, float size, bool bold, gp::Color c, const RECT& rc,
              gp::StringAlignment ha = gp::StringAlignmentCenter, gp::StringAlignment va = gp::StringAlignmentCenter)
    {
        Text(G, s, size, bold, c, static_cast<float>(rc.left), static_cast<float>(rc.top), static_cast<float>(rc.right - rc.left), static_cast<float>(rc.bottom - rc.top), ha, va);
    }

    const gp::Color kBg(255, 238, 238, 236), kWhite(255, 255, 255, 255), kThumb(255, 243, 243, 243), kBlack(255, 17, 17, 17), kGrayText(255, 107, 107, 107),
        kBtn(255, 240, 240, 240), kBtnHover(255, 228, 228, 228), kYellow(255, 255, 220, 61), kYellowHover(255, 255, 208, 20), kFaint(255, 190, 190, 190), kOrange(255, 255, 170, 40);
    const gp::Color kPastel[3] = { gp::Color(255, 233, 243, 223), gp::Color(255, 253, 221, 210), gp::Color(255, 232, 227, 246) };

    // Monitor-shaped box fitted (aspect-correct) into `box` with padding.
    RECT FitMonitor(const RECT& box, int pad)
    {
        const Monitor& m = g.monitors[g.currentMonitor];
        const int aw = box.right - box.left - pad * 2, ah = box.bottom - box.top - pad * 2;
        const double scale = std::min(static_cast<double>(aw) / m.width, static_cast<double>(ah) / m.height);
        const int w = static_cast<int>(m.width * scale), h = static_cast<int>(m.height * scale);
        const int x = box.left + (box.right - box.left - w) / 2, y = box.top + (box.bottom - box.top - h) / 2;
        return Rc(x, y, w, h);
    }

    void DrawZones(gp::Graphics& G, const Entry& e, const RECT& fit, bool numbers, bool useDrag)
    {
        const Monitor& m = g.monitors[g.currentMonitor];
        const auto rects = ZoneRects(e, m.width, m.height, CurrentSpacing(e), useDrag);
        const float sx = static_cast<float>(fit.right - fit.left) / m.width, sy = static_cast<float>(fit.bottom - fit.top) / m.height;
        int n = 0;
        for (const auto& r : rects)
        {
            const float x = fit.left + r.left * sx + 0.8f, y = fit.top + r.top * sy + 0.8f;
            const float w = (r.right - r.left) * sx - 1.6f, h = (r.bottom - r.top) * sy - 1.6f;
            FillRR(G, x, y, w, h, numbers ? 7.f : 4.f, kPastel[n % 3]);
            if (numbers)
            {
                Text(G, std::to_wstring(n + 1), 15, true, kBlack, x, y, w, h, gp::StringAlignmentCenter);
            }
            ++n;
        }
        if (rects.empty())
        {
            Text(G, L"No zones", 12, false, kGrayText, static_cast<float>(fit.left), static_cast<float>(fit.top), static_cast<float>(fit.right - fit.left), static_cast<float>(fit.bottom - fit.top), gp::StringAlignmentCenter);
        }
    }

    void Stepper(gp::Graphics& G, const wchar_t* label, int row, const std::wstring& value, bool enabled, int hMinus, int hPlus)
    {
        Text(G, label, 13, false, kGrayText, 598, static_cast<float>(300 + row * 42), 100, 34);
        const RECT minus = StepRect(row, false), plus = StepRect(row, true);
        const gp::Color txt = enabled ? kBlack : kFaint;
        FillRR(G, minus, 12, enabled && g.hover == hMinus ? kBtnHover : kBtn);
        FillRR(G, plus, 12, enabled && g.hover == hPlus ? kBtnHover : kBtn);
        Text(G, L"−", 17, false, txt, minus);
        Text(G, L"+", 17, false, txt, plus);
        Text(G, value, 14, true, txt, static_cast<float>(minus.right), static_cast<float>(minus.top), static_cast<float>(plus.left - minus.right), 34.f, gp::StringAlignmentCenter);
    }

    void Paint(HDC dc, const RECT& client)
    {
        const int pw = client.right - client.left, ph = client.bottom - client.top;
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, pw, ph);
        HGDIOBJ oldBmp = SelectObject(mem, bmp);
        {
            gp::Graphics G(mem);
            G.SetSmoothingMode(gp::SmoothingModeAntiAlias);
            G.SetTextRenderingHint(gp::TextRenderingHintClearTypeGridFit);
            G.Clear(kBg);
            G.ScaleTransform(g.scale, g.scale);

            const Monitor& m = g.monitors[g.currentMonitor];

            // ---- left: title + tiles --------------------------------------------------------
            Text(G, L"Layouts", 46, true, kBlack, 33, 24, 300, 60);
            Text(G, std::to_wstring(g.entries.size()) + L" layouts", 13, false, kGrayText, 348, 52, 200, 24, gp::StringAlignmentFar);

            G.SetClip(gp::Rect(kGridX - 6, kGridY - 4, kGridR - kGridX + 12, kGridB - kGridY + 4));
            for (int i = 0; i < static_cast<int>(g.entries.size()); ++i)
            {
                const RECT t = TileRect(i);
                if (t.bottom < kGridY - 4 || t.top > kGridB)
                {
                    continue;
                }
                const Entry& e = g.entries[i];
                if (g.hover == H_TILE + i && i != g.selectedEntry)
                {
                    Shadow(G, t, 20, 24, 3);
                }
                FillRR(G, t, 20, kWhite);
                if (i == g.selectedEntry)
                {
                    StrokeRR(G, t, 20, kBlack, 2.f);
                }
                const RECT thumb = Rc(t.left + 12, t.top + 12, kTileW - 24, 84);
                FillRR(G, thumb, 12, kThumb);
                DrawZones(G, e, FitMonitor(thumb, 8), false, false);
                Text(G, DisplayName(e), 13, i == g.selectedEntry, kBlack, static_cast<float>(t.left + 16), static_cast<float>(t.top + 102), kTileW - 40.f, 24.f);
                if (IsApplied(e))
                {
                    FillRR(G, static_cast<float>(t.right - 24), static_cast<float>(t.top + 110), 8, 8, 4, kBlack);
                }
            }
            G.ResetClip();

            // fade the bottom edge of the grid into the background when more rows are hidden
            if (g.scroll < MaxScroll())
            {
                for (int i = 0; i < 18; ++i)
                {
                    gp::SolidBrush fade(gp::Color(static_cast<BYTE>(i * 9), 238, 238, 236));
                    G.FillRectangle(&fade, gp::Rect(kGridX - 6, kGridB - 18 + i, kGridR - kGridX + 12, 1));
                }
            }

            const RECT nb = NewRect();
            FillRR(G, nb, 14, g.hover == H_NEW ? kYellowHover : kYellow);
            Text(G, L"+ New grid", 13, true, kBlack, nb);
            Text(G, g.statusText, 12, false, kGrayText, 168, 498, 372, 40);

            // ---- right panel -------------------------------------------------------------------
            const RECT panel = PanelRect();
            Shadow(G, panel, 28, 20, 14);
            FillRR(G, panel, 28, kWhite);

            Text(G, L"Selected", 12, false, kGrayText, 598, 52, 224, 18);
            Text(G, HasSel() ? DisplayName(g.entries[g.selectedEntry]) : L"", 22, true, kBlack, 598, 70, 224, 36);

            FillRR(G, Rc(598, 116, 224, 40), 14, kThumb);
            const int monCount = static_cast<int>(std::min<size_t>(g.monitors.size(), 4));
            for (int k = 0; k < monCount; ++k)
            {
                const RECT s = SegmentRect(k);
                const RECT seg = Rc(s.left, s.top + 0, s.right - s.left, 32);
                if (k == g.currentMonitor)
                {
                    FillRR(G, seg, 11, kWhite);
                }
                const std::wstring label = monCount <= 2 ? L"Monitor " + std::to_wstring(g.monitors[k].number) : std::to_wstring(g.monitors[k].number);
                Text(G, label, 13, k == g.currentMonitor, k == g.currentMonitor ? kBlack : kGrayText, seg);
            }

            const RECT prev = PreviewRect();
            FillRR(G, prev, 14, kThumb);
            g.monitorRect = FitMonitor(prev, 8);
            if (HasSel())
            {
                const Entry& e = g.entries[g.selectedEntry];
                DrawZones(G, e, g.monitorRect, true, true);
                if (e.custom && e.isGrid)
                {
                    gp::Pen handle(kOrange, 1.5f);
                    handle.SetDashStyle(gp::DashStyleDot);
                    const auto& cp = (g.dragKind == 1) ? g.dragPct : e.colPct;
                    const auto& rp = (g.dragKind == 2) ? g.dragPct : e.rowPct;
                    const float mw = static_cast<float>(g.monitorRect.right - g.monitorRect.left), mh = static_cast<float>(g.monitorRect.bottom - g.monitorRect.top);
                    int acc = 0;
                    for (size_t i = 0; i + 1 < cp.size(); ++i)
                    {
                        acc += cp[i];
                        const float x = g.monitorRect.left + mw * acc / 10000.f;
                        G.DrawLine(&handle, x, static_cast<float>(g.monitorRect.top), x, static_cast<float>(g.monitorRect.bottom));
                    }
                    acc = 0;
                    for (size_t i = 0; i + 1 < rp.size(); ++i)
                    {
                        acc += rp[i];
                        const float y = g.monitorRect.top + mh * acc / 10000.f;
                        G.DrawLine(&handle, static_cast<float>(g.monitorRect.left), y, static_cast<float>(g.monitorRect.right), y);
                    }
                }
            }

            const bool tmpl = IsTemplate();
            const Entry* sel = HasSel() ? &g.entries[g.selectedEntry] : nullptr;
            Stepper(G, L"Zones", 0, CanCount() ? std::to_wstring(sel->zoneCount) : (tmpl ? L"–" : std::to_wstring(sel ? ZoneRects(*sel, 1000, 1000, 0).size() : 0)), CanCount(), H_ZMINUS, H_ZPLUS);
            Stepper(G, L"Spacing", 1, sel && (tmpl ? CanSpace() : true) ? (CurrentSpacing(*sel) > 0 ? std::to_wstring(CurrentSpacing(*sel)) + L" px" : L"Off") : L"–", CanSpace(), H_SMINUS, H_SPLUS);

            const bool ce = CanEdit();
            FillRR(G, RenameRect(), 14, ce && g.hover == H_RENAME ? kBtnHover : kBtn);
            FillRR(G, DeleteRect(), 14, ce && g.hover == H_DELETE ? kBtnHover : kBtn);
            Text(G, L"Rename", 13, false, ce ? kBlack : kFaint, RenameRect());
            Text(G, L"Delete", 13, false, ce ? kBlack : kFaint, DeleteRect());

            const RECT ap = ApplyRect();
            Shadow(G, ap, 18, 44, 10);
            FillRR(G, ap, 18, g.hover == H_APPLY ? gp::Color(255, 45, 45, 45) : kBlack);
            Text(G, L"Apply to Monitor " + std::to_wstring(m.number), 14, true, kWhite, ap);
        }
        BitBlt(dc, client.left, client.top, pw, ph, mem, 0, 0, SRCCOPY);
        SelectObject(mem, oldBmp);
        DeleteObject(bmp);
        DeleteDC(mem);
    }

    // ---- interaction -------------------------------------------------------------------------------

    int HitTest(POINT p)
    {
        if (In(NewRect(), p)) return H_NEW;
        if (In(ApplyRect(), p)) return H_APPLY;
        if (In(RenameRect(), p)) return CanEdit() ? H_RENAME : H_NONE;
        if (In(DeleteRect(), p)) return CanEdit() ? H_DELETE : H_NONE;
        for (int row = 0; row < 2; ++row)
        {
            if (In(StepRect(row, false), p)) return (row == 0 ? CanCount() : CanSpace()) ? (row == 0 ? H_ZMINUS : H_SMINUS) : H_NONE;
            if (In(StepRect(row, true), p)) return (row == 0 ? CanCount() : CanSpace()) ? (row == 0 ? H_ZPLUS : H_SPLUS) : H_NONE;
        }
        for (int k = 0; k < static_cast<int>(std::min<size_t>(g.monitors.size(), 4)); ++k)
        {
            if (In(SegmentRect(k), p)) return H_MON + k;
        }
        if (p.x >= kGridX && p.x < kGridR && p.y >= kGridY && p.y < kGridB)
        {
            for (int i = 0; i < static_cast<int>(g.entries.size()); ++i)
            {
                if (In(TileRect(i), p)) return H_TILE + i;
            }
        }
        return H_NONE;
    }

    // Divider under the cursor in the panel preview: kind 1 = column, 2 = row.
    bool HitDivider(POINT pt, int& kind, int& index)
    {
        if (!HasSel() || !g.entries[g.selectedEntry].custom || !g.entries[g.selectedEntry].isGrid || !In(g.monitorRect, pt))
        {
            return false;
        }
        const Entry& e = g.entries[g.selectedEntry];
        const int tol = 5;
        int acc = 0;
        for (size_t i = 0; i + 1 < e.colPct.size(); ++i)
        {
            acc += e.colPct[i];
            const int x = g.monitorRect.left + static_cast<int>((g.monitorRect.right - g.monitorRect.left) * acc / 10000.0);
            if (std::abs(pt.x - x) <= tol) { kind = 1; index = static_cast<int>(i); return true; }
        }
        acc = 0;
        for (size_t i = 0; i + 1 < e.rowPct.size(); ++i)
        {
            acc += e.rowPct[i];
            const int y = g.monitorRect.top + static_cast<int>((g.monitorRect.bottom - g.monitorRect.top) * acc / 10000.0);
            if (std::abs(pt.y - y) <= tol) { kind = 2; index = static_cast<int>(i); return true; }
        }
        return false;
    }

    void Redraw()
    {
        InvalidateRect(g.window, nullptr, FALSE);
    }

    void DragTo(POINT pt)
    {
        const Entry& e = g.entries[g.selectedEntry];
        const bool col = g.dragKind == 1;
        const auto& original = col ? e.colPct : e.rowPct;
        const int lo = col ? g.monitorRect.left : g.monitorRect.top;
        const int len = col ? (g.monitorRect.right - g.monitorRect.left) : (g.monitorRect.bottom - g.monitorRect.top);
        int boundary = static_cast<int>(std::llround((static_cast<double>((col ? pt.x : pt.y) - lo) / len) * 10000.0));
        int before = 0;
        for (int i = 0; i < g.dragIndex; ++i) before += original[i];
        const int pair = original[g.dragIndex] + original[g.dragIndex + 1];
        constexpr int kMin = 300; // 3 % per track
        boundary = std::clamp(boundary, before + kMin, before + pair - kMin);
        g.dragPct = original;
        g.dragPct[g.dragIndex] = boundary - before;
        g.dragPct[g.dragIndex + 1] = pair - g.dragPct[g.dragIndex];
        Redraw();
    }

    void ReloadAll(const std::wstring& selectUuid = L"")
    {
        LoadEntries();
        LoadApplied();
        SyncTemplateFromApplied();
        int sel = g.selectedEntry;
        if (!selectUuid.empty())
        {
            for (size_t i = 0; i < g.entries.size(); ++i)
            {
                if (g.entries[i].uuid == selectUuid)
                {
                    sel = static_cast<int>(i);
                }
            }
        }
        g.selectedEntry = std::clamp(sel, 0, static_cast<int>(g.entries.size()) - 1);
        g.scroll = std::clamp(g.scroll, 0, MaxScroll());
        Redraw();
    }

    void CommitDrag()
    {
        const Entry& e = g.entries[g.selectedEntry];
        const bool col = g.dragKind == 1;
        const std::vector<int> pct = g.dragPct;
        const std::wstring uuid = e.uuid;
        g.dragKind = 0;
        EditCustom(uuid, [&](json::JsonObject& layout) {
            auto info = layout.GetNamedObject(L"info");
            info.SetNamedValue(col ? L"columns-percentage" : L"rows-percentage", PctArray(pct));
            layout.SetNamedValue(L"info", info);
            return true;
        });
        ReloadAll(uuid);
        SetStatus(L"Layout saved.");
    }

    void SwitchMonitor(int index)
    {
        g.currentMonitor = std::clamp(index, 0, static_cast<int>(g.monitors.size()) - 1);
        LoadApplied();
        SyncTemplateFromApplied();
        Redraw();
    }

    void ApplyAndRefresh()
    {
        ApplyToMonitor();
        LoadApplied();
        Redraw();
    }

    void OnNew()
    {
        std::vector<Field> f{ { L"Name", L"My grid" }, { L"Rows", L"2", true }, { L"Columns", L"3", true } };
        if (!Prompt(g.window, L"New grid layout", f))
        {
            return;
        }
        const int rows = std::clamp(_wtoi(f[1].value.c_str()), 1, 20);
        const int cols = std::clamp(_wtoi(f[2].value.c_str()), 1, 20);
        CreateGrid(f[0].value.empty() ? L"My grid" : f[0].value, rows, cols);
        LoadEntries();
        ReloadAll(g.entries.back().uuid);
        g.scroll = MaxScroll();
        SetStatus(L"Created. Drag the orange dividers to resize, then Apply.");
    }

    void OnRename()
    {
        if (!CanEdit())
        {
            return;
        }
        const Entry e = g.entries[g.selectedEntry];
        std::vector<Field> f{ { L"Name", DisplayName(e) } };
        if (!Prompt(g.window, L"Rename layout", f) || f[0].value.empty())
        {
            return;
        }
        EditCustom(e.uuid, [&](json::JsonObject& layout) {
            layout.SetNamedValue(L"name", json::value(std::wstring_view(f[0].value)));
            return true;
        });
        ReloadAll(e.uuid);
    }

    void OnDelete()
    {
        if (!CanEdit())
        {
            return;
        }
        const Entry e = g.entries[g.selectedEntry];
        if (MessageBoxW(g.window, (L"Delete \"" + DisplayName(e) + L"\"?").c_str(), L"TidyTiles", MB_YESNO | MB_ICONQUESTION) != IDYES)
        {
            return;
        }
        DeleteCustom(e.uuid);
        g.selectedEntry = 0;
        ReloadAll();
    }

    void Activate(int hit, bool doubleClick)
    {
        if (hit >= H_TILE && hit < H_MON)
        {
            g.selectedEntry = hit;
            Redraw();
            if (doubleClick)
            {
                ApplyAndRefresh();
            }
            return;
        }
        if (hit >= H_MON && hit < H_MON + 100)
        {
            SwitchMonitor(hit - H_MON);
            return;
        }
        if (!HasSel())
        {
            return;
        }
        Entry& e = g.entries[g.selectedEntry];
        switch (hit)
        {
        case H_ZMINUS: e.zoneCount = std::max(1, e.zoneCount - 1); Redraw(); break;
        case H_ZPLUS: e.zoneCount = std::min(128, e.zoneCount + 1); Redraw(); break;
        case H_SMINUS: e.spacing = std::max(0, e.spacing - 4); e.showSpacing = e.spacing > 0; Redraw(); break;
        case H_SPLUS: e.spacing = std::min(100, e.spacing + 4); e.showSpacing = true; Redraw(); break;
        case H_RENAME: OnRename(); break;
        case H_DELETE: OnDelete(); break;
        case H_APPLY: ApplyAndRefresh(); break;
        case H_NEW: OnNew(); break;
        }
    }

    POINT ToLogical(LPARAM lp)
    {
        return POINT{ static_cast<LONG>(GET_X_LPARAM(lp) / g.scale), static_cast<LONG>(GET_Y_LPARAM(lp) / g.scale) };
    }

    LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
        case WM_PAINT:
        {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            Paint(dc, rc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
        {
            const POINT pt = ToLogical(lp);
            int kind = 0, index = 0;
            if (HitDivider(pt, kind, index))
            {
                g.dragKind = kind;
                g.dragIndex = index;
                g.dragPct = kind == 1 ? g.entries[g.selectedEntry].colPct : g.entries[g.selectedEntry].rowPct;
                SetCapture(hwnd);
                return 0;
            }
            const int hit = HitTest(pt);
            if (hit != H_NONE)
            {
                Activate(hit, msg == WM_LBUTTONDBLCLK);
            }
            return 0;
        }
        case WM_MOUSEMOVE:
        {
            const POINT pt = ToLogical(lp);
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            if (g.dragKind != 0)
            {
                DragTo(pt);
                return 0;
            }
            const int hit = HitTest(pt);
            int kind = 0, index = 0;
            const bool divider = HitDivider(pt, kind, index);
            SetCursor(LoadCursorW(nullptr, divider ? (kind == 1 ? IDC_SIZEWE : IDC_SIZENS) : (hit != H_NONE ? IDC_HAND : IDC_ARROW)));
            if (hit != g.hover)
            {
                g.hover = hit;
                Redraw();
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            g.hover = H_NONE;
            Redraw();
            return 0;
        case WM_LBUTTONUP:
            if (g.dragKind != 0)
            {
                ReleaseCapture();
                CommitDrag();
            }
            return 0;
        case WM_MOUSEWHEEL:
        {
            const int next = std::clamp(g.scroll - GET_WHEEL_DELTA_WPARAM(wp) * 70 / WHEEL_DELTA, 0, MaxScroll());
            if (next != g.scroll)
            {
                g.scroll = next;
                Redraw();
            }
            return 0;
        }
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE)
            {
                DestroyWindow(hwnd);
            }
            else if (wp == VK_RETURN)
            {
                ApplyAndRefresh();
            }
            return 0;
        case WM_DESTROY:
            g.exitWaiter.stop();
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

namespace NativeEditor
{
    int Run(HINSTANCE instance)
    {
        ULONG_PTR gdiToken = 0;
        gp::GdiplusStartupInput gdiInput;
        gp::GdiplusStartup(&gdiToken, &gdiInput, nullptr);

        LoadMonitors();
        LoadEntries();

        WNDCLASSW wc{};
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = WndProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(100));
        RegisterClassW(&wc);

        g.dpi = static_cast<int>(GetDpiForSystem());
        g.scale = g.dpi / 96.0f;
        NONCLIENTMETRICSW ncm{ sizeof(ncm) };
        SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, g.dpi);
        g.font = CreateFontIndirectW(&ncm.lfMessageFont); // used by the small input prompts

        RECT rc{ 0, 0, S(kLogicalW), S(kLogicalH) };
        const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
        AdjustWindowRectExForDpi(&rc, style, FALSE, 0, g.dpi);
        const int w = rc.right - rc.left, h = rc.bottom - rc.top;
        const Monitor& target = g.monitors[g.currentMonitor];
        // The core stores monitor coordinates in physical pixels; centre on the selected monitor.
        g.window = CreateWindowExW(WS_EX_APPWINDOW, kClass, L"TidyTiles - layouts", style,
                                   target.left + (target.width - w) / 2, target.top + (target.height - h) / 2, w, h,
                                   nullptr, nullptr, instance, nullptr);

        LoadApplied();
        SyncTemplateFromApplied();
        // Pre-select the layout in use.
        for (size_t i = 0; i < g.entries.size(); ++i)
        {
            if (IsApplied(g.entries[i]))
            {
                g.selectedEntry = static_cast<int>(i);
            }
        }
        if (g.selectedEntry < 0 && !g.entries.empty())
        {
            g.selectedEntry = 0;
        }
        // Scroll so that the selected row is visible.
        const int selRow = std::max(g.selectedEntry, 0) / 3;
        g.scroll = std::clamp(selRow >= 2 ? (selRow - 1) * (kTileH + kGap) : 0, 0, MaxScroll());

        // Close together with the core, and when the core asks editors to exit.
        if (g.parentPid != 0)
        {
            std::thread([pid = g.parentPid, hwnd = g.window] {
                if (HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid))
                {
                    WaitForSingleObject(p, INFINITE);
                    CloseHandle(p);
                    PostMessageW(hwnd, WM_CLOSE, 0, 0);
                }
            }).detach();
        }
        g.exitWaiter.start(CommonSharedConstants::FZE_EXIT_EVENT, [](DWORD err) {
            if (err == ERROR_SUCCESS)
            {
                PostMessageW(g.window, WM_CLOSE, 0, 0);
            }
        });

        ShowWindow(g.window, SW_SHOW);
        SetForegroundWindow(g.window);

        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0)
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        DeleteObject(g.font);
        gp::GdiplusShutdown(gdiToken);
        return 0;
    }
}
