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
#include <common/LayoutColors.h>
#include <common/CanvasSpacing.h>
#include <common/LayoutMeta.h>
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
        int paletteIndex = 0; // place in the full list (6 template slots, then custom layouts): the default colour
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
        float offX = 0.f, offY = 0.f; // letterbox offset when the window is larger than the design size

        std::wstring statusText;
        int scroll = 0;       // vertical scroll of the tile grid, px
        int hover = -1;       // hovered hit target id (see Hit)

        // divider dragging
        RECT monitorRect{};  // preview rect of the monitor in client coordinates
        int dragKind = 0;    // 0 none, 1 column divider, 2 row divider

        // card drag (reorder the list)
        RECT normalRect{};   // last window rectangle while neither maximised nor minimised (saved on exit)
        bool startMaximized = false;
        int cardPress = -1;  // card the left button went down on
        POINT cardPressPt{};
        bool cardDrag = false;
        int cardDrop = 0;    // insertion slot among the other cards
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

    void LoadColorOverrides();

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
        int customIdx = 0;
        for (const auto& t : templates)
        {
            Entry e;
            e.paletteIndex = static_cast<int>(&t - templates);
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
            if (layoutmeta::Hidden(e.type))
            {
                continue; // deleted (hidden) built-in layout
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
                        e.showSpacing = Bool(info, L"show-spacing", false); // off until the user turns it on
                        e.spacing = Num(info, L"spacing", 16);
                        for (auto z : info.GetNamedArray(L"zones"))
                        {
                            auto zo = z.GetObjectW();
                            const int x = Num(zo, L"X"), y = Num(zo, L"Y");
                            e.canvasZones.push_back(RECT{ x, y, x + Num(zo, L"width"), y + Num(zo, L"height") });
                        }
                    }
                    e.paletteIndex = 6 + customIdx++;
                    g.entries.push_back(std::move(e));
                }
            }
        }
        catch (...)
        {
            Logger::error(L"Failed to parse custom-layouts.json");
        }
        // user-chosen order (layout-meta.json); layouts it doesn't know keep their natural order at the end
        {
            const auto order = layoutmeta::Order();
            if (!order.empty())
            {
                auto rank = [&](const Entry& e) {
                    const std::wstring& key = e.custom ? e.uuid : e.type;
                    const auto it = std::find(order.begin(), order.end(), key);
                    return static_cast<size_t>(it - order.begin());
                };
                std::stable_sort(g.entries.begin(), g.entries.end(), [&](const Entry& a, const Entry& b) { return rank(a) < rank(b); });
            }
        }
        LoadColorOverrides();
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

    // A drawn (canvas) layout whose zones tile the whole area: only then spacing can be used.
    bool CanvasFills(const Entry& e)
    {
        return e.custom && !e.isGrid && canvasgap::FillsArea(e.canvasZones, e.refW, e.refH);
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
            if (spacing > 0 && CanvasFills(e))
            {
                canvasgap::Apply(out, spacing);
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

        if (!e.custom)
        {
            // Remember the zone count / spacing on the template itself, otherwise switching layouts
            // later (mouse wheel while dragging) rebuilds the template with its stored defaults.
            auto tpl = LoadObject(Cfg(L"layout-templates.json"));
            json::JsonArray arr = tpl.HasKey(L"layout-templates") ? tpl.GetNamedArray(L"layout-templates") : json::JsonArray{};
            bool done = false;
            for (uint32_t i = 0; i < arr.Size(); ++i)
            {
                auto o = arr.GetObjectAt(i);
                if (Str(o, L"type") == e.type)
                {
                    o.SetNamedValue(L"zone-count", json::value(zoneCount));
                    o.SetNamedValue(L"spacing", json::value(spacing));
                    o.SetNamedValue(L"show-spacing", json::value(showSpacing));
                    done = true;
                }
            }
            if (!done)
            {
                json::JsonObject o;
                o.SetNamedValue(L"type", json::value(std::wstring_view(e.type)));
                o.SetNamedValue(L"show-spacing", json::value(showSpacing));
                o.SetNamedValue(L"spacing", json::value(spacing));
                o.SetNamedValue(L"zone-count", json::value(zoneCount));
                o.SetNamedValue(L"sensitivity-radius", json::value(e.sensitivity));
                arr.Append(o);
            }
            tpl.SetNamedValue(L"layout-templates", arr);
            SaveObject(Cfg(L"layout-templates.json"), tpl);
        }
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
    // UI: "Swatch Columns" design. Flat, square, one colour per layout. Everything is drawn with
    // GDI+ in an 880 x 560 logical-pixel space (scaled by the window DPI); there are no child
    // controls. Hit targets are plain rectangles.
    // ---------------------------------------------------------------------------------------------

    namespace gp = Gdiplus;

    constexpr int kLogicalW = 880, kLogicalH = 560;
    // Layout metrics in logical pixels; recomputed from the window size by Relayout().
    constexpr int kMargin = 36, kColGap = 32;
    int kRightW = 194;
    int gW = kLogicalW, gH = kLogicalH;
    int kCardsX = 36, kCardsY = 36, kCardsH = 404, kCardsR = 618;
    int colX = 650, barY = 462, textY = 474, newTop = 504, stepTop = 238, previewH = 108, applyY = 414, renameY = 368, editY = 322;

    void Relayout()
    {
        kRightW = std::clamp(static_cast<int>(gW * 0.2), 194, 300);
        colX = gW - kMargin - kRightW;
        kCardsX = kMargin;
        kCardsY = kMargin;
        kCardsR = colX - kColGap;
        newTop = gH - kMargin - 34;
        textY = newTop - 12 - 20;
        barY = textY - 8 - 6;
        kCardsH = std::max(120, barY - 20 - kCardsY);
        applyY = gH - kMargin - 60;
        renameY = applyY - 10 - 34;
        editY = renameY - 10 - 38;
        // the preview follows the monitor's shape as far as the room above the buttons allows
        const int room = std::max(108, editY - 18 - 102 - 16 - 146);
        int wanted = 108;
        if (!g.monitors.empty() && g.currentMonitor < static_cast<int>(g.monitors.size()) && g.monitors[g.currentMonitor].width > 0)
        {
            const Monitor& m = g.monitors[g.currentMonitor];
            wanted = kRightW * m.height / m.width + 16;
        }
        previewH = std::clamp(wanted, 108, room);
        stepTop = 112 + previewH + 16;
    }
    constexpr int kCardGap = 8, kSelW = 150, kNarrowW = 120, kMinW = 30;

    enum Hit
    {
        H_NONE = -1,
        H_TILE = 0,        // 0..999: a layout card
        H_MON = 1000,      // 1000..1099
        H_ZMINUS = 1100, H_ZPLUS, H_SMINUS, H_SPLUS, H_RENAME, H_DELETE, H_APPLY, H_NEW, H_CLOSE, H_MAX, H_MIN, H_EDITGRID, H_GMINUS, H_GPLUS, H_OMINUS, H_OPLUS,
    };

    using Swatch = LayoutSwatch;
    // Per-layout colour choices (key = uuid, or the template type), cached from layout-colors.json.
    std::map<std::wstring, int> gColorOverrides;
    std::map<std::wstring, std::wstring> gTemplateNames; // user-given names of the built-in layouts
    int gGridCols = 36;                                  // lattice density of the grid editor
    int gOpacity = 26;                                   // transparency of the grids on screen, 0 solid .. 100 invisible

    std::wstring ColorKey(const Entry& e)
    {
        return e.custom ? e.uuid : e.type;
    }

    void LoadColorOverrides()
    {
        gColorOverrides.clear();
        gTemplateNames.clear();
        gGridCols = layoutmeta::GridCols();
        gOpacity = layoutmeta::Opacity();
        for (const Entry& e : g.entries)
        {
            const int o = LayoutColorOverride(ColorKey(e));
            if (o >= 0)
            {
                gColorOverrides[ColorKey(e)] = o;
            }
            if (!e.custom)
            {
                const std::wstring n = layoutmeta::Name(e.type);
                if (!n.empty()) gTemplateNames[e.type] = n;
            }
        }
    }

    const Swatch& SwatchOf(int entryIndex)
    {
        if (entryIndex >= 0 && entryIndex < static_cast<int>(g.entries.size()))
        {
            const auto it = gColorOverrides.find(ColorKey(g.entries[entryIndex]));
            if (it != gColorOverrides.end())
            {
                return LayoutSwatchAt(it->second);
            }
        }
        return LayoutSwatchOf(entryIndex >= 0 && entryIndex < static_cast<int>(g.entries.size()) ? g.entries[entryIndex].paletteIndex : entryIndex);
    }

    RECT Rc(int x, int y, int w, int h)
    {
        return RECT{ x, y, x + w, y + h };
    }

    bool In(const RECT& r, POINT p)
    {
        return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom;
    }

    int NarrowW()
    {
        const int n = static_cast<int>(g.entries.size());
        if (n <= 1)
        {
            return kNarrowW;
        }
        const int fit = ((kCardsR - kCardsX) - kSelW - (n - 1) * kCardGap) / (n - 1);
        // roomy windows get wider cards, but never so wide that the selected one stops standing out
        return std::clamp(fit, kMinW, std::max(64, std::min(kNarrowW, (kCardsR - kCardsX) / 9)));
    }

    int CardW(int i)
    {
        if (i != g.selectedEntry)
        {
            return NarrowW();
        }
        // the selected card takes whatever space the others leave, so the row always spans the full width
        const int n = static_cast<int>(g.entries.size());
        const int slack = (kCardsR - kCardsX) - (kSelW + (n - 1) * (NarrowW() + kCardGap));
        return kSelW + std::max(0, slack);
    }

    int TotalW()
    {
        int w = 0;
        for (int i = 0; i < static_cast<int>(g.entries.size()); ++i)
        {
            w += CardW(i) + (i ? kCardGap : 0);
        }
        return w;
    }

    RECT CardRect(int i)
    {
        int x = kCardsX - g.scroll;
        for (int j = 0; j < i; ++j)
        {
            x += CardW(j) + kCardGap;
        }
        return Rc(x, kCardsY, CardW(i), kCardsH);
    }

    int MaxScroll()
    {
        return std::max(0, TotalW() - (kCardsR - kCardsX));
    }

    // ---- reordering by drag and drop ----
    // The slot is the position the dragged card gets among the others (0 = first).
    int DropSlot(int src, int x)
    {
        int slot = 0;
        for (int j = 0; j < static_cast<int>(g.entries.size()); ++j)
        {
            if (j == src) continue;
            const RECT r = CardRect(j);
            if ((r.left + r.right) / 2 < x) ++slot;
        }
        return slot;
    }

    int DropMarkerX(int src, int slot)
    {
        std::vector<int> others;
        for (int j = 0; j < static_cast<int>(g.entries.size()); ++j)
        {
            if (j != src) others.push_back(j);
        }
        if (others.empty()) return kCardsX;
        return slot < static_cast<int>(others.size()) ? CardRect(others[slot]).left - kCardGap / 2 : CardRect(others.back()).right + kCardGap / 2;
    }

    void SaveOrder()
    {
        std::vector<std::wstring> keys;
        for (const Entry& e : g.entries) keys.push_back(e.custom ? e.uuid : e.type);
        layoutmeta::SetOrder(keys);
    }

    void EnsureSelectedVisible()
    {
        if (g.selectedEntry < 0)
        {
            return;
        }
        const RECT r = CardRect(g.selectedEntry);
        if (r.left < kCardsX)
        {
            g.scroll += r.left - kCardsX;
        }
        else if (r.right > kCardsR)
        {
            g.scroll += r.right - kCardsR;
        }
        g.scroll = std::clamp(g.scroll, 0, MaxScroll());
    }

    RECT SegmentRect(int k)
    {
        const int n = static_cast<int>(std::min<size_t>(g.monitors.size(), 4));
        const int w = (kRightW - 4 * (n - 1)) / n;
        return Rc(colX + k * (w + 4), 58, w, 38);
    }
    RECT PreviewRect() { return Rc(colX, 112, kRightW, previewH); }
    RECT StepRect(int row, bool plus) { return Rc(colX + kRightW - 26 - (plus ? 0 : 70), stepTop + row * 34 + 4, 26, 26); }
    RECT EditRect() { return Rc(colX, editY, kRightW, 38); }
    RECT RenameRect() { return Rc(colX, renameY, (kRightW - 4) / 2, 34); }
    RECT DeleteRect() { return Rc(colX + (kRightW + 4) / 2, renameY, (kRightW - 4) / 2, 34); }
    RECT ApplyRect() { return Rc(colX, applyY, kRightW, 60); }
    RECT NewRect() { return Rc(kCardsX, newTop, 128, 34); }

    bool HasSel() { return g.selectedEntry >= 0 && g.selectedEntry < static_cast<int>(g.entries.size()); }
    bool IsTemplate() { return HasSel() && !g.entries[g.selectedEntry].custom; }
    bool CanCount() { return IsTemplate() && g.entries[g.selectedEntry].type != L"blank"; }
    bool CanSpace()
    {
        if (!HasSel())
        {
            return false;
        }
        const Entry& e = g.entries[g.selectedEntry];
        if (e.custom)
        {
            return e.isGrid || CanvasFills(e); // drawn layouts: only when the zones fill the whole area
        }
        return e.type != L"blank" && e.type != L"focus";
    }
    bool CanEdit() { return HasSel(); } // rename / delete: built-in layouts are renamed and hidden instead

    std::wstring DisplayName(const Entry& e)
    {
        if (!e.custom)
        {
            const auto it = gTemplateNames.find(e.type);
            if (it != gTemplateNames.end()) return it->second;
        }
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

    void FillBox(gp::Graphics& G, const RECT& rc, gp::Color c)
    {
        gp::SolidBrush b(c);
        G.FillRectangle(&b, static_cast<float>(rc.left), static_cast<float>(rc.top), static_cast<float>(rc.right - rc.left), static_cast<float>(rc.bottom - rc.top));
    }

    void FillBox(gp::Graphics& G, float x, float y, float w, float h, gp::Color c)
    {
        gp::SolidBrush b(c);
        G.FillRectangle(&b, x, y, w, h);
    }

    void StrokeBox(gp::Graphics& G, const RECT& rc, gp::Color c, float width)
    {
        gp::Pen pen(c, width);
        pen.SetAlignment(gp::PenAlignmentInset);
        G.DrawRectangle(&pen, static_cast<float>(rc.left), static_cast<float>(rc.top), static_cast<float>(rc.right - rc.left), static_cast<float>(rc.bottom - rc.top));
    }

    // Helvetica Neue if installed, otherwise Arial (the closest thing every Windows has).
    const wchar_t* UiFont()
    {
        static const std::wstring name = [] {
            gp::FontFamily helvetica(L"Helvetica Neue");
            return std::wstring(helvetica.IsAvailable() ? L"Helvetica Neue" : L"Arial");
        }();
        return name.c_str();
    }

    void Text(gp::Graphics& G, const std::wstring& s, float size, bool bold, gp::Color c, float x, float y, float w, float h,
              gp::StringAlignment ha = gp::StringAlignmentNear, gp::StringAlignment va = gp::StringAlignmentCenter)
    {
        // house style: every text is bold and upper case
        (void)bold;
        std::wstring upper = s;
        for (auto& ch : upper) ch = static_cast<wchar_t>(towupper(ch));
        gp::Font font(UiFont(), size, gp::FontStyleBold, gp::UnitPixel);
        gp::StringFormat fmt(gp::StringFormatFlagsNoWrap);
        fmt.SetAlignment(ha);
        fmt.SetLineAlignment(va);
        fmt.SetTrimming(gp::StringTrimmingEllipsisCharacter);
        gp::SolidBrush b(c);
        G.DrawString(upper.c_str(), -1, &font, gp::RectF(x, y, w, h), &fmt, &b);
    }

    void Text(gp::Graphics& G, const std::wstring& s, float size, bool bold, gp::Color c, const RECT& rc,
              gp::StringAlignment ha = gp::StringAlignmentCenter, gp::StringAlignment va = gp::StringAlignmentCenter)
    {
        // All text is upper case / digits, so its visual centre sits above the middle of the line box
        // (no descenders). Nudge it down so labels look centred inside their buttons.
        float dy = 0.f;
        if (va == gp::StringAlignmentCenter)
        {
            gp::Font font(UiFont(), size, gp::FontStyleBold, gp::UnitPixel);
            gp::FontFamily fam;
            font.GetFamily(&fam);
            const float em = static_cast<float>(fam.GetEmHeight(gp::FontStyleBold));
            const float asc = fam.GetCellAscent(gp::FontStyleBold) * size / em;
            const float desc = fam.GetCellDescent(gp::FontStyleBold) * size / em;
            dy = (asc + desc) / 2.f - (asc - 0.36f * size);
            dy += 0.14f * size; // measured: GDI+ still left caps ~1.5px high at 11px
            if (dy < 0.f) dy = 0.f;
        }
        Text(G, s, size, bold, c, static_cast<float>(rc.left), static_cast<float>(rc.top) + dy, static_cast<float>(rc.right - rc.left), static_cast<float>(rc.bottom - rc.top), ha, va);
    }

    const gp::Color kInk(255, 23, 23, 23), kPaper(255, 236, 236, 234), kWhite(255, 255, 255, 255), kBtn(255, 222, 222, 222), kBtnHover(255, 200, 200, 200),
        kMid(255, 77, 77, 77), kFaint(255, 150, 150, 150);

    gp::Color ColorOf(const Swatch& s) { return gp::Color(255, s.r, s.g, s.b); }
    gp::Color TextOn(const Swatch& s) { return s.darkText ? kInk : kWhite; }

    std::wstring Hex(const Swatch& s)
    {
        wchar_t buf[16];
        swprintf_s(buf, L"#%02X%02X%02X", s.r, s.g, s.b);
        return buf;
    }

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

    void DrawZones(gp::Graphics& G, const Entry& e, const RECT& fit, const Swatch& sw, bool useDrag)
    {
        const Monitor& m = g.monitors[g.currentMonitor];
        const auto rects = ZoneRects(e, m.width, m.height, CurrentSpacing(e), useDrag);
        const float sx = static_cast<float>(fit.right - fit.left) / m.width, sy = static_cast<float>(fit.bottom - fit.top) / m.height;
        int n = 0;
        for (const auto& r : rects)
        {
            const float x = fit.left + r.left * sx + 0.6f, y = fit.top + r.top * sy + 0.6f;
            const float w = (r.right - r.left) * sx - 1.2f, h = (r.bottom - r.top) * sy - 1.2f;
            FillBox(G, x, y, w, h, ColorOf(sw));
            Text(G, std::to_wstring(n + 1), 13, true, TextOn(sw), x + 4, y + 2, w - 4, 18, gp::StringAlignmentNear, gp::StringAlignmentNear);
            ++n;
        }
        if (rects.empty())
        {
            Text(G, L"No zones", 11, false, kFaint, static_cast<float>(fit.left), static_cast<float>(fit.top), static_cast<float>(fit.right - fit.left), static_cast<float>(fit.bottom - fit.top), gp::StringAlignmentCenter);
        }
    }

    void Stepper(gp::Graphics& G, const wchar_t* label, int row, const std::wstring& value, bool enabled, int hMinus, int hPlus)
    {
        const float y = static_cast<float>(stepTop + row * 34);
        Text(G, label, 11, true, kInk, static_cast<float>(colX), y, 90, 34);
        const RECT minus = StepRect(row, false), plus = StepRect(row, true);
        const gp::Color txt = enabled ? kInk : kFaint;
        FillBox(G, minus, enabled && g.hover == hMinus ? kBtnHover : kBtn);
        FillBox(G, plus, enabled && g.hover == hPlus ? kBtnHover : kBtn);
        Text(G, L"−", 16, true, txt, minus);
        Text(G, L"+", 16, true, txt, plus);
        Text(G, value, 12, true, txt, static_cast<float>(minus.right), y, static_cast<float>(plus.left - minus.right), 34.f, gp::StringAlignmentCenter);
        FillBox(G, static_cast<float>(colX), y + 33.f, static_cast<float>(kRightW), 1.f, kInk);
    }

    void DrawCard(gp::Graphics& G, int i)
    {
        const RECT r = CardRect(i);
        const Entry& e = g.entries[i];
        const Swatch& sw = SwatchOf(i);
        const gp::Color bg = ColorOf(sw), fg = TextOn(sw);
        const bool selected = i == g.selectedEntry;
        const float w = static_cast<float>(r.right - r.left);

        FillBox(G, r, bg);
        if (selected)
        {
            FillBox(G, static_cast<float>(r.left), static_cast<float>(r.bottom - 8), w, 8.f, sw.darkText ? kInk : kWhite);
        }
        else if (g.hover == H_TILE + i)
        {
            FillBox(G, static_cast<float>(r.left), static_cast<float>(r.top), w, 4.f, fg);
        }

        char numberBuf[8];
        sprintf_s(numberBuf, "%02d", i + 1);
        const std::wstring number(numberBuf, numberBuf + strlen(numberBuf));
        Text(G, number, 11, false, fg, static_cast<float>(r.left + 10), static_cast<float>(r.top + 8), 40, 18);

        if (IsApplied(e))
        {
            if (selected)
            {
                Text(G, L"IN USE", 9, true, fg, static_cast<float>(r.right - 80), static_cast<float>(r.top + 8), 66, 18, gp::StringAlignmentFar);
            }
            else
            {
                FillBox(G, static_cast<float>(r.right - 18), static_cast<float>(r.top + 13), 8.f, 8.f, fg);
            }
        }

        // Name, reading bottom to top.
        std::wstring name = DisplayName(e);
        for (auto& ch : name)
        {
            ch = static_cast<wchar_t>(towlower(ch));
        }
        const float size = selected ? 40.f : (r.right - r.left >= 50 ? 22.f : 16.f);
        const gp::GraphicsState state = G.Save();
        G.TranslateTransform(static_cast<float>(r.left + (selected ? 12 : 10)), static_cast<float>(r.bottom - 62));
        G.RotateTransform(-90.f);
        Text(G, name, size, true, fg, 0, 0, static_cast<float>(kCardsH - 62 - 40), size * 1.3f, gp::StringAlignmentNear, gp::StringAlignmentNear);
        G.Restore(state);

        // HEX (and RGB on the selected card) like a colour swatch.
        Text(G, L"HEX", 9, true, fg, static_cast<float>(r.left + 10), static_cast<float>(r.bottom - 44), 40, 12);
        Text(G, Hex(sw), 9, false, fg, static_cast<float>(r.left + 10), static_cast<float>(r.bottom - 32), w - 12, 12);
        if (selected)
        {
            const float rx = static_cast<float>(r.right - 60);
            Text(G, L"RGB", 9, true, fg, rx, static_cast<float>(r.bottom - 68), 46, 12, gp::StringAlignmentFar);
            Text(G, std::to_wstring(sw.r), 9, false, fg, rx, static_cast<float>(r.bottom - 56), 46, 12, gp::StringAlignmentFar);
            Text(G, std::to_wstring(sw.g), 9, false, fg, rx, static_cast<float>(r.bottom - 44), 46, 12, gp::StringAlignmentFar);
            Text(G, std::to_wstring(sw.b), 9, false, fg, rx, static_cast<float>(r.bottom - 32), 46, 12, gp::StringAlignmentFar);
        }
    }

    void Paint(HDC dc, const RECT& client)
    {
        Relayout();
        const int pw = client.right - client.left, ph = client.bottom - client.top;
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, pw, ph);
        HGDIOBJ oldBmp = SelectObject(mem, bmp);
        {
            gp::Graphics G(mem);
            G.SetSmoothingMode(gp::SmoothingModeAntiAlias);
            G.SetTextRenderingHint(gp::TextRenderingHintAntiAlias);
            G.Clear(kPaper);
            {
                gp::Matrix view(g.scale, 0.f, 0.f, g.scale, g.offX, g.offY);
                G.SetTransform(&view);
            }

            const Monitor& m = g.monitors[g.currentMonitor];

            // ---- layout cards ----------------------------------------------------------------------
            G.SetClip(gp::Rect(kCardsX, kCardsY, kCardsR - kCardsX, kCardsH));
            for (int i = 0; i < static_cast<int>(g.entries.size()); ++i)
            {
                const RECT r = CardRect(i);
                if (r.right < kCardsX || r.left > kCardsR)
                {
                    continue;
                }
                DrawCard(G, i);
            }
            if (g.cardDrag && g.cardPress >= 0 && g.cardPress < static_cast<int>(g.entries.size()))
            {
                FillBox(G, CardRect(g.cardPress), gp::Color(150, 236, 236, 234)); // the card being moved is dimmed
                const int mx = DropMarkerX(g.cardPress, g.cardDrop);
                FillBox(G, static_cast<float>(mx - 2), static_cast<float>(kCardsY), 4.f, static_cast<float>(kCardsH), kInk);
            }
            G.ResetClip();
            if (g.entries.empty())
            {
                Text(G, L"No layouts. Press + NEW GRID, or right-click here to bring back the built-in ones.", 13, false, kMid,
                     static_cast<float>(kCardsX), static_cast<float>(kCardsY), static_cast<float>(kCardsR - kCardsX), static_cast<float>(kCardsH), gp::StringAlignmentCenter);
            }

            FillBox(G, static_cast<float>(kCardsX), static_cast<float>(barY), static_cast<float>(kCardsR - kCardsX), 6.f, kInk);
            Text(G, std::to_wstring(g.entries.size()) + L" layouts · each one has its own colour, every zone of a layout shares it.", 11, false, kMid, static_cast<float>(kCardsX), static_cast<float>(textY), static_cast<float>(kCardsR - kCardsX), 20);

            const RECT nb = NewRect();
            if (g.hover == H_NEW)
            {
                FillBox(G, nb, kInk);
            }
            StrokeBox(G, nb, kInk, 2.f);
            Text(G, L"+ NEW GRID", 11, true, g.hover == H_NEW ? kWhite : kInk, nb);
            Text(G, g.statusText, 11, false, kMid, static_cast<float>(kCardsX + 140), static_cast<float>(newTop), static_cast<float>(kCardsR - kCardsX - 140), 34);

            {
                // window buttons: minimise, maximise/restore, close
                const bool hc = g.hover == H_CLOSE, hx = g.hover == H_MAX, hn = g.hover == H_MIN;
                const float cx = static_cast<float>(gW - 38), mx = cx - 26.f, nx = cx - 52.f;
                if (hn) FillBox(G, nx, 8.f, 24.f, 24.f, kInk);
                if (hx) FillBox(G, mx, 8.f, 24.f, 24.f, kInk);
                if (hc) FillBox(G, cx, 8.f, 24.f, 24.f, kInk);
                gp::Pen pn(hn ? kWhite : kInk, 2.f), px(hx ? kWhite : kInk, 1.6f), pc(hc ? kWhite : kInk, 2.f);
                G.DrawLine(&pn, nx + 6.f, 24.f, nx + 18.f, 24.f);
                if (IsZoomed(g.window))
                {
                    G.DrawRectangle(&px, mx + 8.5f, 17.5f, 8.f, 8.f);
                    G.DrawLine(&px, mx + 11.f, 17.f, mx + 11.f, 14.f);
                    G.DrawLine(&px, mx + 11.f, 14.f, mx + 19.f, 14.f);
                    G.DrawLine(&px, mx + 19.f, 14.f, mx + 19.f, 22.f);
                    G.DrawLine(&px, mx + 19.f, 22.f, mx + 17.f, 22.f);
                }
                else
                {
                    G.DrawRectangle(&px, mx + 6.5f, 14.5f, 11.f, 11.f);
                }
                G.DrawLine(&pc, cx + 7.f, 15.f, cx + 17.f, 25.f);
                G.DrawLine(&pc, cx + 17.f, 15.f, cx + 7.f, 25.f);
            }

            // ---- right column -------------------------------------------------------------------------
            Text(G, L"MONITOR", 11, true, kInk, static_cast<float>(colX), static_cast<float>(kMargin), static_cast<float>(kRightW), 18);
            const int monCount = static_cast<int>(std::min<size_t>(g.monitors.size(), 4));
            for (int k = 0; k < monCount; ++k)
            {
                const RECT s = SegmentRect(k);
                const bool on = k == g.currentMonitor;
                FillBox(G, s, on ? kInk : (g.hover == H_MON + k ? kBtnHover : kBtn));
                Text(G, std::to_wstring(g.monitors[k].number), 13, true, on ? kWhite : kInk, s);
            }

            const RECT prev = PreviewRect();
            g.monitorRect = FitMonitor(prev, 8);
            const Swatch& sel = SwatchOf(std::max(g.selectedEntry, 0));
            const bool darkZones = sel.r + sel.g + sel.b < 300;
            FillBox(G, prev, darkZones ? kBtn : kInk);
            if (HasSel())
            {
                const Entry& e = g.entries[g.selectedEntry];
                DrawZones(G, e, g.monitorRect, sel, true);
                if (e.custom && e.isGrid)
                {
                    gp::Pen handle(kWhite, 1.5f);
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
            const Entry* cur = HasSel() ? &g.entries[g.selectedEntry] : nullptr;
            Stepper(G, L"ZONES", 0, CanCount() ? std::to_wstring(cur->zoneCount) : (tmpl ? L"–" : std::to_wstring(cur ? ZoneRects(*cur, 1000, 1000, 0).size() : 0)), CanCount(), H_ZMINUS, H_ZPLUS);
            Stepper(G, L"GRID", 2, std::to_wstring(gGridCols), true, H_GMINUS, H_GPLUS);
            Stepper(G, L"OPACITY", 3, std::to_wstring(gOpacity), true, H_OMINUS, H_OPLUS);
            Stepper(G, L"SPACING", 1, cur && (tmpl ? CanSpace() : true) ? (CurrentSpacing(*cur) > 0 ? std::to_wstring(CurrentSpacing(*cur)) + L" px" : L"off") : L"–", CanSpace(), H_SMINUS, H_SPLUS);

            const RECT ed = EditRect();
            const bool eg = HasSel();
            if (eg && g.hover == H_EDITGRID) FillBox(G, ed, kInk);
            StrokeBox(G, ed, eg ? kInk : kFaint, 2.f);
            Text(G, L"EDIT GRID", 11, true, eg ? (g.hover == H_EDITGRID ? kWhite : kInk) : kFaint, ed);

            const bool ce = CanEdit();
            const RECT rn = RenameRect(), dl = DeleteRect();
            if (ce && g.hover == H_RENAME) FillBox(G, rn, kInk);
            if (ce && g.hover == H_DELETE) FillBox(G, dl, kInk);
            StrokeBox(G, rn, ce ? kInk : kFaint, 2.f);
            StrokeBox(G, dl, ce ? kInk : kFaint, 2.f);
            Text(G, L"RENAME", 11, true, ce ? (g.hover == H_RENAME ? kWhite : kInk) : kFaint, rn);
            Text(G, L"DELETE", 11, true, ce ? (g.hover == H_DELETE ? kWhite : kInk) : kFaint, dl);

            const RECT ap = ApplyRect();
            FillBox(G, ap, g.hover == H_APPLY ? kMid : kInk);
            const gp::Color accent = sel.darkText ? ColorOf(sel) : kWhite;
            Text(G, L"MONITOR " + std::to_wstring(m.number), 9, true, accent, static_cast<float>(ap.left + 16), static_cast<float>(ap.top + 8), 160, 16);
            Text(G, L"Apply", 20, true, accent, static_cast<float>(ap.left + 16), static_cast<float>(ap.top + 26), 120, 34);
            Text(G, L"→", 20, true, accent, static_cast<float>(ap.right - 50), static_cast<float>(ap.top + 26), 34, 34, gp::StringAlignmentFar);
        }
        BitBlt(dc, client.left, client.top, pw, ph, mem, 0, 0, SRCCOPY);
        SelectObject(mem, oldBmp);
        DeleteObject(bmp);
        DeleteDC(mem);
    }

    // ---- interaction -------------------------------------------------------------------------------

    int HitTest(POINT p)
    {
        if (p.y >= 8 && p.y < 32)
        {
            if (p.x >= gW - 38 && p.x < gW - 14) return H_CLOSE;
            if (p.x >= gW - 64 && p.x < gW - 40) return H_MAX;
            if (p.x >= gW - 90 && p.x < gW - 66) return H_MIN;
        }
        if (In(NewRect(), p)) return H_NEW;
        if (In(ApplyRect(), p)) return H_APPLY;
        if (In(EditRect(), p)) return HasSel() ? H_EDITGRID : H_NONE;
        if (In(RenameRect(), p)) return CanEdit() ? H_RENAME : H_NONE;
        if (In(DeleteRect(), p)) return CanEdit() ? H_DELETE : H_NONE;
        for (int row = 0; row < 4; ++row)
        {
            const bool on = row == 0 ? CanCount() : (row == 1 ? CanSpace() : true);
            const int minus = row == 0 ? H_ZMINUS : (row == 1 ? H_SMINUS : (row == 2 ? H_GMINUS : H_OMINUS));
            const int plus = row == 0 ? H_ZPLUS : (row == 1 ? H_SPLUS : (row == 2 ? H_GPLUS : H_OPLUS));
            if (In(StepRect(row, false), p)) return on ? minus : H_NONE;
            if (In(StepRect(row, true), p)) return on ? plus : H_NONE;
        }
        for (int k = 0; k < static_cast<int>(std::min<size_t>(g.monitors.size(), 4)); ++k)
        {
            if (In(SegmentRect(k), p)) return H_MON + k;
        }
        if (p.x >= kCardsX && p.x < kCardsR && p.y >= kCardsY && p.y < kCardsY + kCardsH)
        {
            for (int i = 0; i < static_cast<int>(g.entries.size()); ++i)
            {
                if (In(CardRect(i), p)) return H_TILE + i;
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
                if (ColorKey(g.entries[i]) == selectUuid)
                {
                    sel = static_cast<int>(i);
                }
            }
        }
        g.selectedEntry = g.entries.empty() ? -1 : std::clamp(sel, 0, static_cast<int>(g.entries.size()) - 1);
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

    constexpr int kMaxLayouts = 12; // the most layouts the list holds (built-in ones included)

    bool AtLayoutLimit()
    {
        if (static_cast<int>(g.entries.size()) < kMaxLayouts)
        {
            return false;
        }
        SetStatus(L"Maximum " + std::to_wstring(kMaxLayouts) + L" layouts. Delete one first.");
        return true;
    }

    // ---- "New grid" dialog: six ready-made starting points ----------------------------------------
    namespace np
    {
        struct Preset
        {
            const wchar_t* name;
            std::vector<RECT> zones; // x, y, right, bottom on a 1000 x 1000 canvas
        };

        const std::vector<Preset>& Presets()
        {
            static const std::vector<Preset> presets = {
                { L"Uno", { { 200, 120, 800, 880 } } },
                { L"Akimbo", { { 0, 0, 500, 1000 }, { 500, 0, 1000, 1000 } } },
                { L"Trinity", { { 0, 0, 500, 1000 }, { 500, 0, 1000, 500 }, { 500, 500, 1000, 1000 } } },
                { L"Quartet", { { 0, 0, 500, 500 }, { 500, 0, 1000, 500 }, { 0, 500, 500, 1000 }, { 500, 500, 1000, 1000 } } },
                { L"Quintet", { { 0, 0, 333, 500 }, { 333, 0, 667, 500 }, { 667, 0, 1000, 500 }, { 0, 500, 500, 1000 }, { 500, 500, 1000, 1000 } } },
                { L"Sextet", { { 0, 0, 333, 500 }, { 333, 0, 667, 500 }, { 667, 0, 1000, 500 }, { 0, 500, 333, 1000 }, { 333, 500, 667, 1000 }, { 667, 500, 1000, 1000 } } },
            };
            return presets;
        }

        constexpr int kW = 840, kH = 300, kCardW = 118, kCardGap = 12, kPrevH = 84, kPad = 36;

        struct St
        {
            HWND wnd = nullptr;
            int hover = -1; // 0..5 a preset, 100 the cancel button
            int chosen = -1;
            bool done = false;
        } st;

        RECT CardBox(int i) { return Rc(kPad + i * (kCardW + kCardGap), 96, kCardW, 20 + 6 + kPrevH); }
        RECT PrevBox(int i) { const RECT c = CardBox(i); return Rc(c.left, c.top + 26, kCardW, kPrevH); }
        RECT CancelBox() { return Rc(kW - kPad - 110, 232, 110, 34); }

        int Hit(POINT p)
        {
            for (int i = 0; i < 6; ++i)
            {
                if (In(CardBox(i), p)) return i;
            }
            return In(CancelBox(), p) ? 100 : -1;
        }

        void Paint(HDC dc)
        {
            const float s = g.dpi / 96.f;
            const int pw = static_cast<int>(kW * s), ph = static_cast<int>(kH * s);
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, pw, ph);
            HGDIOBJ old = SelectObject(mem, bmp);
            {
                gp::Graphics G(mem);
                G.SetSmoothingMode(gp::SmoothingModeAntiAlias);
                G.SetTextRenderingHint(gp::TextRenderingHintAntiAlias);
                G.Clear(kPaper);
                gp::Matrix view(s, 0.f, 0.f, s, 0.f, 0.f);
                G.SetTransform(&view);

                Text(G, L"NEW GRID", 18, true, kInk, kPad, 26, 400, 28);
                Text(G, L"Pick a starting point. You can reshape it afterwards with Edit Grid.", 12, false, kMid, kPad, 58, 600, 20);

                const auto& presets = Presets();
                for (int i = 0; i < 6; ++i)
                {
                    const RECT c = CardBox(i), pv = PrevBox(i);
                    const bool hot = st.hover == i;
                    Text(G, presets[i].name, 13, true, kInk, static_cast<float>(c.left), static_cast<float>(c.top), static_cast<float>(kCardW), 22.f);
                    FillBox(G, pv, kInk);
                    static const int kTint[6] = { 2, 1, 0, 10, 8, 6 }; // blue, orange, yellow, green, violet, teal
                    const Swatch& sw = LayoutSwatchAt(kTint[i]);
                    for (const RECT& z : presets[i].zones)
                    {
                        const float x = pv.left + 6 + (kCardW - 12) * z.left / 1000.f, y = pv.top + 6 + (kPrevH - 12) * z.top / 1000.f;
                        const float w = (kCardW - 12) * (z.right - z.left) / 1000.f - 2.f, h = (kPrevH - 12) * (z.bottom - z.top) / 1000.f - 2.f;
                        FillBox(G, x + 1, y + 1, w, h, ColorOf(sw));
                    }
                    if (hot)
                    {
                        RECT outline = pv;
                        InflateRect(&outline, 3, 3);
                        StrokeBox(G, outline, kInk, 3.f);
                    }
                }

                const RECT cb = CancelBox();
                StrokeBox(G, cb, kInk, 2.f);
                if (st.hover == 100) FillBox(G, cb, kBtn);
                Text(G, L"CANCEL", 11, true, kInk, cb);
                StrokeBox(G, Rc(0, 0, kW, kH), kInk, 4.f);
            }
            BitBlt(dc, 0, 0, pw, ph, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteObject(bmp);
            DeleteDC(mem);
        }

        LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
        {
            const float s = g.dpi / 96.f;
            const POINT pt{ static_cast<LONG>(GET_X_LPARAM(lp) / s), static_cast<LONG>(GET_Y_LPARAM(lp) / s) };
            switch (msg)
            {
            case WM_PAINT:
            {
                PAINTSTRUCT ps;
                HDC dc = BeginPaint(hwnd, &ps);
                Paint(dc);
                EndPaint(hwnd, &ps);
                return 0;
            }
            case WM_ERASEBKGND:
                return 1;
            case WM_MOUSEMOVE:
            {
                TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&tme);
                const int h = Hit(pt);
                SetCursor(LoadCursorW(nullptr, h >= 0 ? IDC_HAND : IDC_ARROW));
                if (h != st.hover)
                {
                    st.hover = h;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }
            case WM_MOUSELEAVE:
                st.hover = -1;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            case WM_LBUTTONDOWN:
            {
                const int h = Hit(pt);
                if (h >= 0 && h < 6) st.chosen = h;
                if (h >= 0) st.done = true;
                return 0;
            }
            case WM_KEYDOWN:
                if (wp == VK_ESCAPE) st.done = true;
                else if (wp >= '1' && wp <= '6') { st.chosen = static_cast<int>(wp - '1'); st.done = true; }
                return 0;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        }

        // Shows the dialog; returns the chosen preset index or -1.
        int Pick()
        {
            static bool registered = false;
            if (!registered)
            {
                WNDCLASSW wc{};
                wc.lpfnWndProc = Proc;
                wc.hInstance = GetModuleHandleW(nullptr);
                wc.lpszClassName = L"TidyTiles_NewGrid";
                RegisterClassW(&wc);
                registered = true;
            }
            st = St{};
            const float s = g.dpi / 96.f;
            const int w = static_cast<int>(kW * s), h = static_cast<int>(kH * s);
            RECT owner{};
            GetWindowRect(g.window, &owner);
            const int x = owner.left + ((owner.right - owner.left) - w) / 2, y = owner.top + ((owner.bottom - owner.top) - h) / 2;
            st.wnd = CreateWindowExW(WS_EX_TOOLWINDOW, L"TidyTiles_NewGrid", L"New grid", WS_POPUP, x, y, w, h, g.window, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!st.wnd)
            {
                return -1;
            }
            EnableWindow(g.window, FALSE);
            ShowWindow(st.wnd, SW_SHOW);
            SetForegroundWindow(st.wnd);
            SetFocus(st.wnd);
            MSG msg;
            while (!st.done)
            {
                const BOOL r = GetMessageW(&msg, nullptr, 0, 0);
                if (r <= 0)
                {
                    if (r == 0) PostQuitMessage(static_cast<int>(msg.wParam));
                    break;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            EnableWindow(g.window, TRUE);
            DestroyWindow(st.wnd);
            SetForegroundWindow(g.window);
            return st.chosen;
        }
    }

    // A new custom layout made of the given zones (1000 x 1000 canvas); returns its uuid.
    std::wstring CreateCanvas(const std::wstring& name, const std::vector<RECT>& zones)
    {
        json::JsonArray zl;
        for (const RECT& r : zones)
        {
            json::JsonObject z;
            z.SetNamedValue(L"X", json::value(static_cast<int>(r.left)));
            z.SetNamedValue(L"Y", json::value(static_cast<int>(r.top)));
            z.SetNamedValue(L"width", json::value(static_cast<int>(r.right - r.left)));
            z.SetNamedValue(L"height", json::value(static_cast<int>(r.bottom - r.top)));
            zl.Append(z);
        }
        json::JsonObject info;
        info.SetNamedValue(L"ref-width", json::value(1000));
        info.SetNamedValue(L"ref-height", json::value(1000));
        info.SetNamedValue(L"zones", zl);
        info.SetNamedValue(L"sensitivity-radius", json::value(20));
        const std::wstring id = NewGuid();
        json::JsonObject layout;
        layout.SetNamedValue(L"uuid", json::value(std::wstring_view(id)));
        layout.SetNamedValue(L"name", json::value(std::wstring_view(name)));
        layout.SetNamedValue(L"type", json::value(L"canvas"));
        layout.SetNamedValue(L"info", info);
        auto root = LoadObject(Cfg(L"custom-layouts.json"));
        json::JsonArray list = root.HasKey(L"custom-layouts") ? root.GetNamedArray(L"custom-layouts") : json::JsonArray{};
        list.Append(layout);
        root.SetNamedValue(L"custom-layouts", list);
        SaveObject(Cfg(L"custom-layouts.json"), root);
        return id;
    }

    void OnNew()
    {
        if (AtLayoutLimit())
        {
            return;
        }
        const int pick = np::Pick();
        if (pick < 0)
        {
            return;
        }
        const auto& preset = np::Presets()[pick];
        const std::wstring id = CreateCanvas(preset.name, preset.zones);
        ReloadAll(id);
        g.scroll = MaxScroll();
        EnsureSelectedVisible();
        SetStatus(L"Created \"" + std::wstring(preset.name) + L"\". Use Edit Grid to reshape it, then Apply.");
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
        if (e.custom)
        {
            EditCustom(e.uuid, [&](json::JsonObject& layout) {
                layout.SetNamedValue(L"name", json::value(std::wstring_view(f[0].value)));
                return true;
            });
        }
        else
        {
            layoutmeta::Set(e.type, &f[0].value, nullptr);
        }
        ReloadAll(ColorKey(e));
    }

    void OnDelete()
    {
        if (!CanEdit())
        {
            return;
        }
        const Entry e = g.entries[g.selectedEntry];
        std::wstring question = L"Delete \"" + DisplayName(e) + L"\"?";
        if (!e.custom)
        {
            question += L"\n\nBuilt-in layouts are only hidden. Right-click an empty spot in the list to bring them back.";
        }
        if (MessageBoxW(g.window, question.c_str(), L"TidyTiles", MB_YESNO | MB_ICONQUESTION) != IDYES)
        {
            return;
        }
        if (e.custom)
        {
            DeleteCustom(e.uuid);
        }
        else
        {
            const bool yes = true;
            layoutmeta::Set(e.type, nullptr, &yes);
        }
        ReloadAll();
    }

    // ---------------------------------------------------------------------------------------------
    // Full-screen grid editor ("Edit Grid"). The screen is dimmed, a lattice is drawn over the work
    // area and zones snap to it. Zones are saved as a canvas layout (reference size = work area).
    // ---------------------------------------------------------------------------------------------

    namespace ge
    {
        struct Cell
        {
            int x0, y0, x1, y1; // lattice units, x1/y1 exclusive
        };

        enum { M_L = 1, M_R = 2, M_T = 4, M_B = 8 };
        enum { B_NONE = 0, B_CANCEL, B_SAVE, B_ADD, B_DELETE };

        struct Ed
        {
            HWND wnd = nullptr;
            HDC mem = nullptr;
            HBITMAP dib = nullptr;
            void* bits = nullptr;
            int monX = 0, monY = 0, W = 0, H = 0; // the whole monitor (dimmed)
            int ax = 0, ay = 0, aw = 0, ah = 0;   // work area inside the window
            float u = 1.f;
            int cols = 0, rows = 0;
            std::vector<Cell> zones;
            std::vector<std::vector<Cell>> undo;
            int sel = -1;
            Swatch sw{};
            std::wstring name, uuid;
            std::wstring replaceType; // built-in template this edit replaces (hidden on save)
            int replaceColor = -1;    // palette index the replacement inherits
            bool showSpacing = false; // kept from the layout being edited
            int spacing = 16;
            int sensitivity = 20;
            bool done = false, saved = false;
            int dragMode = 0; // 0 none, 1 move, 2 resize
            int dragMask = 0;
            POINT dragStart{};
            Cell dragOrig{};
            int hoverBtn = B_NONE;
            int hoverZone = -1;
        } d;

        int Px(int cx) { return d.ax + static_cast<int>(std::llround(static_cast<double>(cx) * d.aw / d.cols)); }
        int Py(int cy) { return d.ay + static_cast<int>(std::llround(static_cast<double>(cy) * d.ah / d.rows)); }
        int Cx(int px) { return std::clamp(static_cast<int>(std::llround((px - d.ax) * static_cast<double>(d.cols) / d.aw)), 0, d.cols); }
        int Cy(int py) { return std::clamp(static_cast<int>(std::llround((py - d.ay) * static_cast<double>(d.rows) / d.ah)), 0, d.rows); }
        RECT RectOf(const Cell& c) { return RECT{ Px(c.x0), Py(c.y0), Px(c.x1), Py(c.y1) }; }

        RECT BtnRect(int id)
        {
            const int w = static_cast<int>(132 * d.u), h = static_cast<int>(40 * d.u), m = static_cast<int>(24 * d.u), gap = static_cast<int>(10 * d.u);
            const int y = d.ay + d.ah - m - h;
            switch (id)
            {
            case B_SAVE: return RECT{ d.ax + d.aw - m - w, y, d.ax + d.aw - m, y + h };
            case B_CANCEL: return RECT{ d.ax + d.aw - m - 2 * w - gap, y, d.ax + d.aw - m - w - gap, y + h };
            case B_ADD: return RECT{ d.ax + m, y, d.ax + m + w, y + h };
            default: return RECT{ d.ax + m + w + gap, y, d.ax + m + 2 * w + gap, y + h };
            }
        }

        int HitButton(POINT p)
        {
            for (int id = B_CANCEL; id <= B_DELETE; ++id)
            {
                const RECT r = BtnRect(id);
                if (p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom) return id;
            }
            return B_NONE;
        }

        // Topmost zone under the pointer (the selected one wins); `mask` says which edges are grabbed.
        int HitZone(POINT p, int& mask)
        {
            const int t = static_cast<int>(7 * d.u);
            std::vector<int> order;
            if (d.sel >= 0) order.push_back(d.sel);
            for (int i = static_cast<int>(d.zones.size()) - 1; i >= 0; --i)
                if (i != d.sel) order.push_back(i);
            for (int i : order)
            {
                const RECT r = RectOf(d.zones[i]);
                if (p.x < r.left - t || p.x >= r.right + t || p.y < r.top - t || p.y >= r.bottom + t) continue;
                const int tx = std::min<int>(t, (r.right - r.left) / 3), ty = std::min<int>(t, (r.bottom - r.top) / 3);
                mask = 0;
                if (std::abs(p.x - r.left) <= tx) mask |= M_L; else if (std::abs(p.x - r.right) <= tx) mask |= M_R;
                if (std::abs(p.y - r.top) <= ty) mask |= M_T; else if (std::abs(p.y - r.bottom) <= ty) mask |= M_B;
                // outside the rectangle without touching an edge zone: not a hit
                if (mask == 0 && (p.x < r.left || p.x >= r.right || p.y < r.top || p.y >= r.bottom)) continue;
                return i;
            }
            mask = 0;
            return -1;
        }

        void Present()
        {
            POINT src{ 0, 0 }, dst{ d.monX, d.monY };
            SIZE sz{ d.W, d.H };
            BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
            HDC scr = GetDC(nullptr);
            UpdateLayeredWindow(d.wnd, scr, &dst, &sz, d.mem, &src, 0, &bf, ULW_ALPHA);
            ReleaseDC(nullptr, scr);
        }

        void PushUndo()
        {
            d.undo.push_back(d.zones);
            if (d.undo.size() > 100) d.undo.erase(d.undo.begin());
        }

        void Paint()
        {
            gp::Bitmap bmp(d.W, d.H, d.W * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(d.bits));
            gp::Graphics G(&bmp);
            G.SetTextRenderingHint(gp::TextRenderingHintAntiAlias);

            // dim the whole screen with a light grey veil
            G.SetCompositingMode(gp::CompositingModeSourceCopy);
            FillBox(G, 0.f, 0.f, static_cast<float>(d.W), static_cast<float>(d.H), gp::Color(206, 232, 232, 230));
            G.SetCompositingMode(gp::CompositingModeSourceOver);

            // lattice
            G.SetSmoothingMode(gp::SmoothingModeNone);
            gp::Pen fine(gp::Color(44, 23, 23, 23), 1.f), strong(gp::Color(86, 23, 23, 23), 1.f);
            for (int c = 0; c <= d.cols; ++c) G.DrawLine(c % 4 == 0 ? &strong : &fine, Px(c), d.ay, Px(c), d.ay + d.ah);
            for (int r = 0; r <= d.rows; ++r) G.DrawLine(r % 4 == 0 ? &strong : &fine, d.ax, Py(r), d.ax + d.aw, Py(r));
            gp::Pen frame(kInk, 2.f);
            G.DrawRectangle(&frame, d.ax, d.ay, d.aw - 1, d.ah - 1);
            G.SetSmoothingMode(gp::SmoothingModeAntiAlias);

            // zones, the selected one last so it is never hidden
            std::vector<int> order;
            for (int i = 0; i < static_cast<int>(d.zones.size()); ++i) if (i != d.sel) order.push_back(i);
            if (d.sel >= 0 && d.sel < static_cast<int>(d.zones.size())) order.push_back(d.sel);
            const gp::Color fill(255, d.sw.r, d.sw.g, d.sw.b);
            const gp::Color txt = d.sw.darkText ? kInk : kWhite;
            for (int i : order)
            {
                const RECT r = RectOf(d.zones[i]);
                FillBox(G, r, fill);
                StrokeBox(G, r, kPaper, 2.f * d.u);
                const float w = static_cast<float>(r.right - r.left), h = static_cast<float>(r.bottom - r.top);
                const float fs = std::clamp((std::min)(w, h) * 0.16f, 12.f * d.u, 30.f * d.u);
                char nb[8];
                sprintf_s(nb, "%02d", i + 1);
                const std::wstring num(nb, nb + strlen(nb));
                Text(G, num, fs, false, txt, r.left + 10 * d.u, r.top + 8 * d.u, w - 20 * d.u, fs * 1.5f);
                if (i == d.sel || i == d.hoverZone)
                {
                    const Cell& c = d.zones[i];
                    Text(G, std::to_wstring(c.x1 - c.x0) + L" × " + std::to_wstring(c.y1 - c.y0), 11.f * d.u, true, txt,
                         r.left + 10 * d.u, r.bottom - 30 * d.u, w - 20 * d.u, 22 * d.u);
                }
            }
            if (d.sel >= 0 && d.sel < static_cast<int>(d.zones.size()))
            {
                const RECT r = RectOf(d.zones[d.sel]);
                StrokeBox(G, r, kInk, 3.f * d.u);
                const float hs = 10.f * d.u;
                const float xs[3] = { static_cast<float>(r.left), (r.left + r.right) / 2.f, static_cast<float>(r.right) };
                const float ys[3] = { static_cast<float>(r.top), (r.top + r.bottom) / 2.f, static_cast<float>(r.bottom) };
                for (int ix = 0; ix < 3; ++ix)
                    for (int iy = 0; iy < 3; ++iy)
                    {
                        if (ix == 1 && iy == 1) continue;
                        FillBox(G, xs[ix] - hs / 2, ys[iy] - hs / 2, hs, hs, kWhite);
                        gp::Pen hp(kInk, 2.f);
                        G.DrawRectangle(&hp, xs[ix] - hs / 2, ys[iy] - hs / 2, hs, hs);
                    }
            }

            // header
            Text(G, L"EDIT GRID", 11.f * d.u, true, kMid, d.ax + 24 * d.u, d.ay + 20 * d.u, 300 * d.u, 18 * d.u);
            Text(G, d.name, 30.f * d.u, false, kInk, d.ax + 24 * d.u, d.ay + 38 * d.u, 700 * d.u, 44 * d.u);

            // buttons: black text, flat, same as the main window
            const struct { int id; const wchar_t* label; bool on; } btns[] = {
                { B_ADD, L"+ ADD ZONE", true },
                { B_DELETE, L"DELETE ZONE", d.sel >= 0 },
                { B_CANCEL, L"CANCEL", true },
                { B_SAVE, L"SAVE", !d.zones.empty() },
            };
            for (const auto& b : btns)
            {
                const RECT r = BtnRect(b.id);
                FillBox(G, r, kPaper);
                const bool hot = b.on && d.hoverBtn == b.id;
                if (hot) FillBox(G, r, kInk);
                StrokeBox(G, r, b.on ? kInk : kFaint, 2.f * d.u);
                Text(G, b.label, 12.f * d.u, true, b.on ? (hot ? kWhite : kInk) : kFaint, r);
            }
            const RECT hintFrom = BtnRect(B_DELETE), hintTo = BtnRect(B_CANCEL);
            Text(G, L"Drag a zone or its edges · arrows move · shift+arrows resize · ctrl+arrows move the left/top edge · del removes · ctrl+Z undo · enter saves · esc cancels",
                 10.5f * d.u, false, kMid, static_cast<float>(hintFrom.right + 16 * d.u), static_cast<float>(hintFrom.top),
                 static_cast<float>(hintTo.left - hintFrom.right - 32 * d.u), static_cast<float>(hintFrom.bottom - hintFrom.top));
            G.Flush(gp::FlushIntentionSync);
            Present();
        }

        void AddZone(int cx, int cy)
        {
            PushUndo();
            const int w = std::min(6, d.cols), h = std::min(4, d.rows);
            Cell c{ std::clamp(cx - w / 2, 0, d.cols - w), std::clamp(cy - h / 2, 0, d.rows - h), 0, 0 };
            c.x1 = c.x0 + w;
            c.y1 = c.y0 + h;
            d.zones.push_back(c);
            d.sel = static_cast<int>(d.zones.size()) - 1;
        }

        void DeleteSel()
        {
            if (d.sel < 0 || d.sel >= static_cast<int>(d.zones.size())) return;
            PushUndo();
            d.zones.erase(d.zones.begin() + d.sel);
            d.sel = d.zones.empty() ? -1 : std::min(d.sel, static_cast<int>(d.zones.size()) - 1);
        }

        void Save()
        {
            if (d.zones.empty()) return;
            json::JsonArray zl;
            for (const Cell& c : d.zones)
            {
                json::JsonObject z;
                z.SetNamedValue(L"X", json::value(Px(c.x0) - d.ax));
                z.SetNamedValue(L"Y", json::value(Py(c.y0) - d.ay));
                z.SetNamedValue(L"width", json::value(Px(c.x1) - Px(c.x0)));
                z.SetNamedValue(L"height", json::value(Py(c.y1) - Py(c.y0)));
                zl.Append(z);
            }
            json::JsonObject info;
            info.SetNamedValue(L"ref-width", json::value(d.aw));
            info.SetNamedValue(L"ref-height", json::value(d.ah));
            info.SetNamedValue(L"zones", zl);
            info.SetNamedValue(L"sensitivity-radius", json::value(d.sensitivity));
            info.SetNamedValue(L"show-spacing", json::value(d.showSpacing));
            info.SetNamedValue(L"spacing", json::value(d.spacing));
            json::JsonObject layout;
            layout.SetNamedValue(L"uuid", json::value(std::wstring_view(d.uuid)));
            layout.SetNamedValue(L"name", json::value(std::wstring_view(d.name)));
            layout.SetNamedValue(L"type", json::value(L"canvas"));
            layout.SetNamedValue(L"info", info);

            auto root = LoadObject(Cfg(L"custom-layouts.json"));
            json::JsonArray list = root.HasKey(L"custom-layouts") ? root.GetNamedArray(L"custom-layouts") : json::JsonArray{};
            bool replaced = false;
            for (uint32_t i = 0; i < list.Size(); ++i)
            {
                if (Str(list.GetObjectAt(i), L"uuid") == d.uuid)
                {
                    list.SetAt(i, layout);
                    replaced = true;
                    break;
                }
            }
            if (!replaced) list.Append(layout);
            root.SetNamedValue(L"custom-layouts", list);
            SaveObject(Cfg(L"custom-layouts.json"), root);
            if (!d.replaceType.empty())
            {
                const bool yes = true;
                layoutmeta::Set(d.replaceType, nullptr, &yes);
                if (d.replaceColor >= 0) SetLayoutColorOverride(d.uuid, d.replaceColor);
                // the replacement takes the template's place in the list
                std::vector<std::wstring> keys;
                for (const Entry& x : g.entries) keys.push_back(!x.custom && x.type == d.replaceType ? d.uuid : (x.custom ? x.uuid : x.type));
                if (std::find(keys.begin(), keys.end(), d.uuid) == keys.end()) keys.push_back(d.uuid);
                layoutmeta::SetOrder(keys);
            }
            d.saved = true;
            d.done = true;
        }

        void KeyDown(WPARAM vk)
        {
            const bool shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0;
            switch (vk)
            {
            case VK_ESCAPE: d.done = true; return;
            case VK_RETURN: Save(); return;
            case VK_DELETE: DeleteSel(); break;
            case VK_INSERT: AddZone(d.cols / 2, d.rows / 2); break;
            case 'Z':
                if (ctrl && !d.undo.empty())
                {
                    d.zones = d.undo.back();
                    d.undo.pop_back();
                    d.sel = std::min(d.sel, static_cast<int>(d.zones.size()) - 1);
                }
                break;
            case VK_TAB:
                if (!d.zones.empty())
                {
                    const int n = static_cast<int>(d.zones.size());
                    d.sel = d.sel < 0 ? 0 : (d.sel + (shift ? n - 1 : 1)) % n;
                }
                break;
            case VK_LEFT:
            case VK_RIGHT:
            case VK_UP:
            case VK_DOWN:
            {
                if (d.sel < 0 && !d.zones.empty()) { d.sel = 0; break; }
                if (d.sel < 0) break;
                const int dx = vk == VK_LEFT ? -1 : (vk == VK_RIGHT ? 1 : 0), dy = vk == VK_UP ? -1 : (vk == VK_DOWN ? 1 : 0);
                Cell c = d.zones[d.sel];
                if (ctrl)
                {
                    c.x0 = std::clamp(c.x0 + dx, 0, c.x1 - 1);
                    c.y0 = std::clamp(c.y0 + dy, 0, c.y1 - 1);
                }
                else if (shift)
                {
                    c.x1 = std::clamp(c.x1 + dx, c.x0 + 1, d.cols);
                    c.y1 = std::clamp(c.y1 + dy, c.y0 + 1, d.rows);
                }
                else
                {
                    const int w = c.x1 - c.x0, h = c.y1 - c.y0;
                    c.x0 = std::clamp(c.x0 + dx, 0, d.cols - w);
                    c.y0 = std::clamp(c.y0 + dy, 0, d.rows - h);
                    c.x1 = c.x0 + w;
                    c.y1 = c.y0 + h;
                }
                const Cell& o = d.zones[d.sel];
                if (c.x0 != o.x0 || c.y0 != o.y0 || c.x1 != o.x1 || c.y1 != o.y1)
                {
                    PushUndo();
                    d.zones[d.sel] = c;
                }
                break;
            }
            default: return;
            }
            Paint();
        }

        LPCWSTR CursorFor(int mask, bool inside)
        {
            if (mask == (M_L | M_T) || mask == (M_R | M_B)) return IDC_SIZENWSE;
            if (mask == (M_R | M_T) || mask == (M_L | M_B)) return IDC_SIZENESW;
            if (mask & (M_L | M_R)) return IDC_SIZEWE;
            if (mask & (M_T | M_B)) return IDC_SIZENS;
            return inside ? IDC_SIZEALL : IDC_ARROW;
        }

        LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
        {
            const POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            switch (msg)
            {
            case WM_LBUTTONDOWN:
            case WM_LBUTTONDBLCLK:
            {
                const int b = HitButton(p);
                if (b != B_NONE)
                {
                    if (b == B_CANCEL) d.done = true;
                    else if (b == B_SAVE) Save();
                    else if (b == B_ADD) { AddZone(d.cols / 2, d.rows / 2); Paint(); }
                    else if (b == B_DELETE) { DeleteSel(); Paint(); }
                    return 0;
                }
                int mask = 0;
                const int z = HitZone(p, mask);
                if (z < 0)
                {
                    d.sel = -1;
                    if (msg == WM_LBUTTONDBLCLK && p.x >= d.ax && p.x < d.ax + d.aw && p.y >= d.ay && p.y < d.ay + d.ah)
                    {
                        AddZone(Cx(p.x), Cy(p.y));
                    }
                    Paint();
                    return 0;
                }
                d.sel = z;
                PushUndo();
                d.dragMode = mask ? 2 : 1;
                d.dragMask = mask;
                d.dragStart = p;
                d.dragOrig = d.zones[z];
                SetCapture(hwnd);
                Paint();
                return 0;
            }
            case WM_MOUSEMOVE:
            {
                if (d.dragMode != 0 && d.sel >= 0)
                {
                    Cell c = d.dragOrig;
                    if (d.dragMode == 1)
                    {
                        const int dx = static_cast<int>(std::llround((p.x - d.dragStart.x) * static_cast<double>(d.cols) / d.aw));
                        const int dy = static_cast<int>(std::llround((p.y - d.dragStart.y) * static_cast<double>(d.rows) / d.ah));
                        const int w = c.x1 - c.x0, h = c.y1 - c.y0;
                        c.x0 = std::clamp(c.x0 + dx, 0, d.cols - w);
                        c.y0 = std::clamp(c.y0 + dy, 0, d.rows - h);
                        c.x1 = c.x0 + w;
                        c.y1 = c.y0 + h;
                    }
                    else
                    {
                        const int cx = Cx(p.x), cy = Cy(p.y);
                        if (d.dragMask & M_L) c.x0 = std::clamp(cx, 0, c.x1 - 1);
                        if (d.dragMask & M_R) c.x1 = std::clamp(cx, c.x0 + 1, d.cols);
                        if (d.dragMask & M_T) c.y0 = std::clamp(cy, 0, c.y1 - 1);
                        if (d.dragMask & M_B) c.y1 = std::clamp(cy, c.y0 + 1, d.rows);
                    }
                    d.zones[d.sel] = c;
                    Paint();
                    return 0;
                }
                int mask = 0;
                const int z = HitZone(p, mask);
                const int b = HitButton(p);
                if (z != d.hoverZone || b != d.hoverBtn)
                {
                    d.hoverZone = z;
                    d.hoverBtn = b;
                    Paint();
                }
                return 0;
            }
            case WM_LBUTTONUP:
                if (d.dragMode != 0)
                {
                    d.dragMode = 0;
                    ReleaseCapture();
                    Paint();
                }
                return 0;
            case WM_SETCURSOR:
            {
                POINT cp;
                GetCursorPos(&cp);
                ScreenToClient(hwnd, &cp);
                int mask = 0;
                int z = HitZone(cp, mask);
                if (d.dragMode != 0) { mask = d.dragMask; z = d.sel; }
                SetCursor(LoadCursorW(nullptr, HitButton(cp) ? IDC_HAND : CursorFor(mask, z >= 0)));
                return TRUE;
            }
            case WM_KEYDOWN:
                KeyDown(wp);
                return 0;
            case WM_CLOSE:
                d.done = true;
                return 0;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
    }

    void OnEditGrid()
    {
        if (!HasSel())
        {
            return;
        }
        using namespace ge;
        const Entry e = g.entries[g.selectedEntry];
        const Monitor& m = g.monitors[g.currentMonitor];
        const RECT mon{ m.left, m.top, m.left + m.width, m.top + m.height };
        MONITORINFO mi{ sizeof(mi) };
        if (!GetMonitorInfoW(MonitorFromRect(&mon, MONITOR_DEFAULTTONEAREST), &mi))
        {
            return;
        }

        d = Ed{};
        d.monX = mon.left;
        d.monY = mon.top;
        d.W = mon.right - mon.left;
        d.H = mon.bottom - mon.top;
        d.ax = mi.rcWork.left - mon.left;
        d.ay = mi.rcWork.top - mon.top;
        d.aw = mi.rcWork.right - mi.rcWork.left;
        d.ah = mi.rcWork.bottom - mi.rcWork.top;
        d.u = g.dpi / 96.f;
        d.sw = SwatchOf(g.selectedEntry);
        d.sensitivity = e.sensitivity;
        d.showSpacing = e.showSpacing;
        d.spacing = e.spacing;
        d.uuid = e.custom ? e.uuid : NewGuid();
        d.name = DisplayName(e);
        if (!e.custom)
        {
            // Built-in layouts can't be edited in place: saving creates a custom layout with the
            // same name and colour and hides the original, so it behaves as if it was edited.
            d.replaceType = e.type;
            const auto it = gColorOverrides.find(ColorKey(e));
            d.replaceColor = it != gColorOverrides.end() ? it->second : e.paletteIndex;
        }

        // lattice of roughly square cells, about 40 px (at 100 %) wide
        d.cols = std::clamp(gGridCols, 8, 96);
        d.rows = std::max(6, static_cast<int>(std::lround(d.ah / (static_cast<double>(d.aw) / d.cols))));
        for (const RECT& r : ZoneRects(e, d.aw, d.ah, 0))
        {
            Cell c{ Cx(r.left + d.ax), Cy(r.top + d.ay), Cx(r.right + d.ax), Cy(r.bottom + d.ay) };
            if (c.x1 <= c.x0) c.x1 = std::min(c.x0 + 1, d.cols), c.x0 = c.x1 - 1;
            if (c.y1 <= c.y0) c.y1 = std::min(c.y0 + 1, d.rows), c.y0 = c.y1 - 1;
            d.zones.push_back(c);
        }
        d.sel = d.zones.empty() ? -1 : 0;

        static bool registered = false;
        if (!registered)
        {
            WNDCLASSW wc{};
            wc.style = CS_DBLCLKS;
            wc.lpfnWndProc = ge::Proc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"TidyTiles_GridEditor";
            RegisterClassW(&wc);
            registered = true;
        }

        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = d.W;
        bi.bmiHeader.biHeight = -d.H;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        d.mem = CreateCompatibleDC(nullptr);
        d.dib = CreateDIBSection(d.mem, &bi, DIB_RGB_COLORS, &d.bits, nullptr, 0);
        HGDIOBJ oldBmp = SelectObject(d.mem, d.dib);

        d.wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"TidyTiles_GridEditor", L"TidyTiles - edit grid", WS_POPUP,
                                d.monX, d.monY, d.W, d.H, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (d.wnd && d.dib)
        {
            ShowWindow(g.window, SW_HIDE);
            Paint();
            ShowWindow(d.wnd, SW_SHOW);
            SetForegroundWindow(d.wnd);
            SetFocus(d.wnd);

            MSG msg;
            while (!d.done)
            {
                const BOOL r = GetMessageW(&msg, nullptr, 0, 0);
                if (r <= 0)
                {
                    if (r == 0) PostQuitMessage(static_cast<int>(msg.wParam)); // pass a quit on to the main loop
                    break;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        if (d.wnd) DestroyWindow(d.wnd);
        SelectObject(d.mem, oldBmp);
        DeleteObject(d.dib);
        DeleteDC(d.mem);
        d.wnd = nullptr;

        ShowWindow(g.window, SW_SHOW);
        SetForegroundWindow(g.window);
        if (d.saved)
        {
            ReloadAll(d.uuid);
            SetStatus(L"Saved \"" + d.name + L"\".");
        }
    }

    // SPACING stepper: 4 px per click; off at 0. Custom layouts keep it in their own JSON.
    void StepSpacing(Entry& e, bool plus)
    {
        if (plus)
        {
            if (!e.showSpacing || e.spacing <= 0)
            {
                e.showSpacing = true;
                if (e.spacing <= 0) e.spacing = 4;
            }
            else
            {
                e.spacing = std::min(100, e.spacing + 4);
            }
        }
        else
        {
            if (!e.showSpacing)
            {
                return;
            }
            e.spacing = std::max(0, e.spacing - 4);
            e.showSpacing = e.spacing > 0;
        }
        if (e.custom)
        {
            const bool show = e.showSpacing;
            const int sp = e.spacing;
            EditCustom(e.uuid, [&](json::JsonObject& layout) {
                auto info = layout.GetNamedObject(L"info");
                info.SetNamedValue(L"show-spacing", json::value(show));
                info.SetNamedValue(L"spacing", json::value(sp));
                layout.SetNamedValue(L"info", info);
                return true;
            });
        }
        Redraw();
    }

    void Activate(int hit, bool doubleClick)
    {
        if (hit >= H_TILE && hit < H_MON)
        {
            g.selectedEntry = hit;
            EnsureSelectedVisible();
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
        if (hit == H_CLOSE)
        {
            DestroyWindow(g.window);
            return;
        }
        if (hit == H_OMINUS || hit == H_OPLUS)
        {
            gOpacity = std::clamp(gOpacity + (hit == H_OPLUS ? 10 : -10), 0, 100);
            layoutmeta::SetOpacity(gOpacity);
            Redraw();
            return;
        }
        if (hit == H_GMINUS || hit == H_GPLUS)
        {
            gGridCols = std::clamp(gGridCols + (hit == H_GPLUS ? 4 : -4), 8, 96);
            layoutmeta::SetGridCols(gGridCols);
            Redraw();
            return;
        }
        if (hit == H_MAX)
        {
            ShowWindow(g.window, IsZoomed(g.window) ? SW_RESTORE : SW_MAXIMIZE);
            return;
        }
        if (hit == H_MIN)
        {
            ShowWindow(g.window, SW_MINIMIZE);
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
        case H_SMINUS: StepSpacing(e, false); break;
        case H_SPLUS: StepSpacing(e, true); break;
        case H_EDITGRID: OnEditGrid(); break;
        case H_RENAME: OnRename(); break;
        case H_DELETE: OnDelete(); break;
        case H_APPLY: ApplyAndRefresh(); break;
        case H_NEW: OnNew(); break;
        }
    }

    POINT ToLogical(LPARAM lp)
    {
        return POINT{ static_cast<LONG>((GET_X_LPARAM(lp) - g.offX) / g.scale), static_cast<LONG>((GET_Y_LPARAM(lp) - g.offY) / g.scale) };
    }

    std::wstring DuplicateCustom(const std::wstring& uuid)
    {
        auto root = LoadObject(Cfg(L"custom-layouts.json"));
        json::JsonArray list = root.HasKey(L"custom-layouts") ? root.GetNamedArray(L"custom-layouts") : json::JsonArray{};
        for (uint32_t i = 0; i < list.Size(); ++i)
        {
            auto o = list.GetObjectAt(i);
            if (Str(o, L"uuid") == uuid)
            {
                json::JsonObject copy = json::JsonObject::Parse(o.Stringify());
                const std::wstring id = NewGuid();
                copy.SetNamedValue(L"uuid", json::value(std::wstring_view(id)));
                copy.SetNamedValue(L"name", json::value(std::wstring_view(Str(o, L"name") + L" copy")));
                list.Append(copy);
                root.SetNamedValue(L"custom-layouts", list);
                SaveObject(Cfg(L"custom-layouts.json"), root);
                return id;
            }
        }
        return L"";
    }

    // "Make a copy": any layout becomes a new custom layout placed right after the original, with its colour.
    std::wstring MakeCopy(const Entry& e)
    {
        std::wstring id;
        if (e.custom)
        {
            id = DuplicateCustom(e.uuid);
        }
        else
        {
            // a built-in layout is frozen into a canvas layout of the zones it has on this monitor
            const Monitor& m = g.monitors[g.currentMonitor];
            const RECT mon{ m.left, m.top, m.left + m.width, m.top + m.height };
            MONITORINFO mi{ sizeof(mi) };
            if (!GetMonitorInfoW(MonitorFromRect(&mon, MONITOR_DEFAULTTONEAREST), &mi)) return L"";
            const int aw = mi.rcWork.right - mi.rcWork.left, ah = mi.rcWork.bottom - mi.rcWork.top;
            json::JsonArray zl;
            for (const RECT& r : ZoneRects(e, aw, ah, CurrentSpacing(e)))
            {
                json::JsonObject z;
                z.SetNamedValue(L"X", json::value(static_cast<int>(r.left)));
                z.SetNamedValue(L"Y", json::value(static_cast<int>(r.top)));
                z.SetNamedValue(L"width", json::value(static_cast<int>(r.right - r.left)));
                z.SetNamedValue(L"height", json::value(static_cast<int>(r.bottom - r.top)));
                zl.Append(z);
            }
            json::JsonObject info;
            info.SetNamedValue(L"ref-width", json::value(aw));
            info.SetNamedValue(L"ref-height", json::value(ah));
            info.SetNamedValue(L"zones", zl);
            info.SetNamedValue(L"sensitivity-radius", json::value(e.sensitivity));
            id = NewGuid();
            json::JsonObject layout;
            layout.SetNamedValue(L"uuid", json::value(std::wstring_view(id)));
            layout.SetNamedValue(L"name", json::value(std::wstring_view(DisplayName(e) + L" copy")));
            layout.SetNamedValue(L"type", json::value(L"canvas"));
            layout.SetNamedValue(L"info", info);
            auto root = LoadObject(Cfg(L"custom-layouts.json"));
            json::JsonArray list = root.HasKey(L"custom-layouts") ? root.GetNamedArray(L"custom-layouts") : json::JsonArray{};
            list.Append(layout);
            root.SetNamedValue(L"custom-layouts", list);
            SaveObject(Cfg(L"custom-layouts.json"), root);
        }
        if (id.empty()) return id;

        // same colour as the original, and right behind it in the list
        const auto it = gColorOverrides.find(ColorKey(e));
        SetLayoutColorOverride(id, it != gColorOverrides.end() ? it->second : e.paletteIndex);
        std::vector<std::wstring> keys;
        for (const Entry& x : g.entries)
        {
            keys.push_back(ColorKey(x));
            if (ColorKey(x) == ColorKey(e)) keys.push_back(id);
        }
        layoutmeta::SetOrder(keys);
        return id;
    }

    // Right-click menu of a layout card.
    void OnCardMenu(int entryIndex, POINT screenPt)
    {
        g.selectedEntry = entryIndex;
        EnsureSelectedVisible();
        Redraw();
        UpdateWindow(g.window);
        const Entry e = g.entries[entryIndex];
        enum { C_APPLY = 1, C_EDIT, C_RENAME, C_DUP, C_DELETE, C_COLOR_DEFAULT = 50, C_COLOR = 100 };
        HMENU menu = CreatePopupMenu();
        HMENU colors = CreatePopupMenu();
        std::vector<HBITMAP> bitmaps;

        const int current = [&] {
            const auto it = gColorOverrides.find(ColorKey(e));
            return it == gColorOverrides.end() ? -1 : it->second;
        }();
        AppendMenuW(colors, MF_STRING | (current < 0 ? MF_CHECKED : 0), C_COLOR_DEFAULT, L"DEFAULT");
        AppendMenuW(colors, MF_SEPARATOR, 0, nullptr);
        HDC screen = GetDC(nullptr);
        for (int i = 0; i < LayoutSwatchCount; ++i)
        {
            const LayoutSwatch& sw = LayoutSwatchAt(i);
            HDC mem = CreateCompatibleDC(screen);
            HBITMAP bmp = CreateCompatibleBitmap(screen, 16, 16);
            HGDIOBJ old = SelectObject(mem, bmp);
            HBRUSH br = CreateSolidBrush(RGB(sw.r, sw.g, sw.b));
            RECT r{ 0, 0, 16, 16 };
            FillRect(mem, &r, br);
            FrameRect(mem, &r, static_cast<HBRUSH>(GetStockObject(GRAY_BRUSH)));
            DeleteObject(br);
            SelectObject(mem, old);
            DeleteDC(mem);
            bitmaps.push_back(bmp);
            MENUITEMINFOW mi{ sizeof(mi) };
            mi.fMask = MIIM_ID | MIIM_STRING | MIIM_BITMAP | MIIM_STATE;
            mi.wID = C_COLOR + i;
            std::wstring colorName = LayoutSwatchName(i);
            for (auto& ch : colorName) ch = static_cast<wchar_t>(towupper(ch));
            mi.dwTypeData = colorName.data();
            mi.hbmpItem = bmp;
            mi.fState = current == i ? MFS_CHECKED : MFS_UNCHECKED;
            InsertMenuItemW(colors, static_cast<UINT>(-1), TRUE, &mi);
        }
        ReleaseDC(nullptr, screen);

        const Monitor& m = g.monitors[g.currentMonitor];
        AppendMenuW(menu, MF_STRING, C_APPLY, (L"APPLY TO MONITOR " + std::to_wstring(m.number)).c_str());
        AppendMenuW(menu, MF_STRING, C_EDIT, L"EDIT GRID");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, C_RENAME, L"RENAME...");
        AppendMenuW(menu, MF_STRING | (e.type == L"blank" ? MF_GRAYED : 0), C_DUP, L"MAKE A COPY");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(colors), L"CHANGE COLOR");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, C_DELETE, L"DELETE GRID");

        const int cmd = static_cast<int>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, g.window, nullptr));
        DestroyMenu(menu); // also destroys the submenu
        for (HBITMAP b : bitmaps) DeleteObject(b);

        if (cmd == C_APPLY) ApplyAndRefresh();
        else if (cmd == C_EDIT) OnEditGrid();
        else if (cmd == C_RENAME) OnRename();
        else if (cmd == C_DELETE) OnDelete();
        else if (cmd == C_DUP)
        {
            if (AtLayoutLimit()) return;
            const std::wstring id = MakeCopy(e);
            if (!id.empty()) ReloadAll(id);
        }
        else if (cmd == C_COLOR_DEFAULT || (cmd >= C_COLOR && cmd < C_COLOR + LayoutSwatchCount))
        {
            const int idx = cmd == C_COLOR_DEFAULT ? -1 : cmd - C_COLOR;
            SetLayoutColorOverride(ColorKey(e), idx);
            if (idx < 0) gColorOverrides.erase(ColorKey(e)); else gColorOverrides[ColorKey(e)] = idx;
            Redraw();
        }
    }

    LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
        case WM_RBUTTONUP:
        {
            const int hit = HitTest(ToLogical(lp));
            if (hit >= H_TILE && hit < H_MON)
            {
                POINT sp{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
                ClientToScreen(hwnd, &sp);
                OnCardMenu(hit, sp);
            }
            else if (hit == H_NONE)
            {
                const POINT lg = ToLogical(lp);
                if (lg.x >= kCardsX && lg.x < kCardsR && lg.y >= kCardsY && lg.y < kCardsY + kCardsH)
                {
                    POINT sp{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
                    ClientToScreen(hwnd, &sp);
                    HMENU menu = CreatePopupMenu();
                    AppendMenuW(menu, MF_STRING, 1, L"RESTORE BUILT-IN LAYOUTS");
                    if (TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, sp.x, sp.y, 0, hwnd, nullptr) == 1)
                    {
                        layoutmeta::ShowAllTemplates();
                        ReloadAll();
                    }
                    DestroyMenu(menu);
                }
            }
            return 0;
        }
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
        case WM_SIZE:
        {
            // Scale the whole design to fit the window and centre it.
            const float w = static_cast<float>(LOWORD(lp)), h = static_cast<float>(HIWORD(lp));
            if (w > 0 && h > 0)
            {
                g.scale = g.dpi / 96.0f;
                g.offX = g.offY = 0.f;
                gW = static_cast<int>(w / g.scale);
                gH = static_cast<int>(h / g.scale);
                Relayout();
                g.scroll = std::clamp(g.scroll, 0, MaxScroll());
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_GETMINMAXINFO:
        {
            // A borderless window would otherwise maximise over the taskbar.
            MONITORINFO mi{ sizeof(mi) };
            if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi))
            {
                auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
                mm->ptMaxPosition = POINT{ mi.rcWork.left - mi.rcMonitor.left, mi.rcWork.top - mi.rcMonitor.top };
                mm->ptMaxSize = POINT{ mi.rcWork.right - mi.rcWork.left, mi.rcWork.bottom - mi.rcWork.top };
                mm->ptMinTrackSize = POINT{ S(720), S(540) };
            }
            return 0;
        }
        case WM_NCHITTEST:
        {
            // No title bar: dragging an empty spot moves the window.
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            if (!IsZoomed(hwnd))
            {
                // resize handles along the edges and corners of the borderless window
                RECT wr;
                GetWindowRect(hwnd, &wr);
                const int b = std::max(6, S(6));
                const bool l = pt.x < wr.left + b, r = pt.x >= wr.right - b, t = pt.y < wr.top + b, bt = pt.y >= wr.bottom - b;
                if (t && l) return HTTOPLEFT;
                if (t && r) return HTTOPRIGHT;
                if (bt && l) return HTBOTTOMLEFT;
                if (bt && r) return HTBOTTOMRIGHT;
                if (l) return HTLEFT;
                if (r) return HTRIGHT;
                if (t) return HTTOP;
                if (bt) return HTBOTTOM;
            }
            ScreenToClient(hwnd, &pt);
            const POINT lg{ static_cast<LONG>((pt.x - g.offX) / g.scale), static_cast<LONG>((pt.y - g.offY) / g.scale) };
            int kind = 0, index = 0;
            const bool inList = lg.x >= kCardsX && lg.x < kCardsR && lg.y >= kCardsY && lg.y < kCardsY + kCardsH;
            if (g.dragKind == 0 && !inList && HitTest(lg) == H_NONE && !HitDivider(lg, kind, index))
            {
                return HTCAPTION;
            }
            return HTCLIENT;
        }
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
                if (msg == WM_LBUTTONDOWN && hit >= H_TILE && hit < H_MON)
                {
                    g.cardPress = hit - H_TILE;
                    g.cardPressPt = pt;
                    g.cardDrag = false;
                    SetCapture(hwnd);
                }
            }
            return 0;
        }
        case WM_MOUSEMOVE:
        {
            const POINT pt = ToLogical(lp);
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            if (g.cardPress >= 0)
            {
                if (!g.cardDrag && (std::abs(pt.x - g.cardPressPt.x) > 6 || std::abs(pt.y - g.cardPressPt.y) > 6))
                {
                    g.cardDrag = true;
                }
                if (g.cardDrag)
                {
                    // near either end of the list the row scrolls along
                    if (pt.x < kCardsX + 24) g.scroll = std::clamp(g.scroll - 14, 0, MaxScroll());
                    else if (pt.x > kCardsR - 24) g.scroll = std::clamp(g.scroll + 14, 0, MaxScroll());
                    g.cardDrop = DropSlot(g.cardPress, pt.x);
                    SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
                    Redraw();
                }
                return 0;
            }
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
        case WM_CAPTURECHANGED:
            g.cardPress = -1;
            g.cardDrag = false;
            return 0;
        case WM_MOUSELEAVE:
            g.hover = H_NONE;
            Redraw();
            return 0;
        case WM_LBUTTONUP:
            if (g.cardPress >= 0)
            {
                const int src = g.cardPress;
                const bool moved = g.cardDrag;
                g.cardPress = -1;
                g.cardDrag = false;
                ReleaseCapture();
                if (moved && src < static_cast<int>(g.entries.size()))
                {
                    const int slot = std::clamp(g.cardDrop, 0, static_cast<int>(g.entries.size()) - 1);
                    if (slot != src)
                    {
                        Entry e = std::move(g.entries[src]);
                        g.entries.erase(g.entries.begin() + src);
                        g.entries.insert(g.entries.begin() + slot, std::move(e));
                        g.selectedEntry = slot;
                        SaveOrder();
                        EnsureSelectedVisible();
                    }
                }
                Redraw();
                return 0;
            }
            if (g.dragKind != 0)
            {
                ReleaseCapture();
                CommitDrag();
            }
            return 0;
        case WM_MOUSEWHEEL:
        {
            // The wheel scrolls the row of cards sideways when there are more layouts than fit.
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
        case WM_MOVE:
            if (!IsZoomed(hwnd) && !IsIconic(hwnd)) GetWindowRect(hwnd, &g.normalRect);
            return 0;
        case WM_DESTROY:
        {
            layoutmeta::WindowState s;
            s.x = g.normalRect.left;
            s.y = g.normalRect.top;
            s.w = g.normalRect.right - g.normalRect.left;
            s.h = g.normalRect.bottom - g.normalRect.top;
            s.maximized = IsZoomed(hwnd) != FALSE;
            layoutmeta::SetWindowState(s);
            g.exitWaiter.stop();
            PostQuitMessage(0);
            return 0;
        }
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
        const DWORD style = WS_POPUP | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
        AdjustWindowRectExForDpi(&rc, style, FALSE, 0, g.dpi);
        const int w = rc.right - rc.left, h = rc.bottom - rc.top;
        const Monitor& target = g.monitors[g.currentMonitor];
        // The core stores monitor coordinates in physical pixels; centre on the selected monitor,
        // unless a position from the last session is still on a connected monitor.
        int wx = target.left + (target.width - w) / 2, wy = target.top + (target.height - h) / 2, ww = w, wh = h;
        const auto saved = layoutmeta::GetWindowState();
        if (saved.valid)
        {
            const RECT sr{ saved.x, saved.y, saved.x + saved.w, saved.y + saved.h };
            if (saved.hasPos && MonitorFromRect(&sr, MONITOR_DEFAULTTONULL))
            {
                wx = saved.x, wy = saved.y, ww = std::max(saved.w, S(720)), wh = std::max(saved.h, S(540));
            }
            else if (!saved.hasPos)
            {
                // shipped default: the saved size, centred on the monitor (and never larger than it)
                ww = std::min(std::max(saved.w, S(720)), static_cast<int>(target.width));
                wh = std::min(std::max(saved.h, S(540)), static_cast<int>(target.height));
                wx = target.left + (target.width - ww) / 2;
                wy = target.top + (target.height - wh) / 2;
            }
        }
        g.window = CreateWindowExW(WS_EX_APPWINDOW, kClass, L"TidyTiles - layouts", style, wx, wy, ww, wh,
                                   nullptr, nullptr, instance, nullptr);
        GetWindowRect(g.window, &g.normalRect);
        g.startMaximized = saved.valid && saved.maximized;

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
        EnsureSelectedVisible();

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

        ShowWindow(g.window, g.startMaximized ? SW_SHOWMAXIMIZED : SW_SHOW);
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
