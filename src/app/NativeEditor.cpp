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

        HWND monitorCombo = nullptr, list = nullptr, zoneEdit = nullptr, zoneSpin = nullptr, spacingCheck = nullptr, spacingEdit = nullptr;
        HWND btnApply = nullptr, btnNew = nullptr, btnRename = nullptr, btnDelete = nullptr, status = nullptr;
        RECT previewArea{};
        bool updatingControls = false;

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
        if (g.spacingCheck && SendMessageW(g.spacingCheck, BM_GETCHECK, 0, 0) != BST_CHECKED)
        {
            return 0;
        }
        wchar_t t[16] = {};
        GetWindowTextW(g.spacingEdit, t, 16);
        return std::clamp(_wtoi(t), 0, 200);
    }

    int CurrentZoneCount(const Entry& e)
    {
        wchar_t t[16] = {};
        GetWindowTextW(g.zoneEdit, t, 16);
        return std::clamp(_wtoi(t), 1, 128);
    }

    // ---------------------------------------------------------------------------------------------
    // Persisting
    // ---------------------------------------------------------------------------------------------

    void SetStatus(const std::wstring& text)
    {
        SetWindowTextW(g.status, text.c_str());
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
            zoneCount = CurrentZoneCount(e);
            showSpacing = SendMessageW(g.spacingCheck, BM_GETCHECK, 0, 0) == BST_CHECKED;
            wchar_t t[16] = {};
            GetWindowTextW(g.spacingEdit, t, 16);
            spacing = std::clamp(_wtoi(t), 0, 200);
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

    LRESULT CALLBACK PromptProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM)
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
        return DefWindowProcW(hwnd, msg, wp, 0);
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
    // UI
    // ---------------------------------------------------------------------------------------------

    void RefreshList()
    {
        SendMessageW(g.list, LB_RESETCONTENT, 0, 0);
        for (const auto& e : g.entries)
        {
            const bool applied = e.uuid == g.appliedUuid && (e.custom ? g.appliedType == L"custom" : e.type == g.appliedType);
            SendMessageW(g.list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>((std::wstring(applied ? L"●  " : L"     ") + e.title).c_str()));
        }
        if (g.selectedEntry >= 0 && g.selectedEntry < static_cast<int>(g.entries.size()))
        {
            SendMessageW(g.list, LB_SETCURSEL, g.selectedEntry, 0);
        }
    }

    void UpdateControlsForSelection()
    {
        g.updatingControls = true;
        const bool has = g.selectedEntry >= 0;
        const bool tmpl = has && !g.entries[g.selectedEntry].custom;
        const bool countable = tmpl && g.entries[g.selectedEntry].type != L"blank";
        EnableWindow(g.zoneEdit, countable);
        EnableWindow(g.zoneSpin, countable);
        EnableWindow(g.spacingCheck, tmpl && g.entries[g.selectedEntry].type != L"focus" && g.entries[g.selectedEntry].type != L"blank");
        EnableWindow(g.spacingEdit, tmpl && g.entries[g.selectedEntry].type != L"focus" && g.entries[g.selectedEntry].type != L"blank");
        EnableWindow(g.btnApply, has);
        EnableWindow(g.btnRename, has && !tmpl);
        EnableWindow(g.btnDelete, has && !tmpl);
        if (tmpl)
        {
            const Entry& e = g.entries[g.selectedEntry];
            SetWindowTextW(g.zoneEdit, std::to_wstring(e.zoneCount).c_str());
            SendMessageW(g.spacingCheck, BM_SETCHECK, e.showSpacing ? BST_CHECKED : BST_UNCHECKED, 0);
            SetWindowTextW(g.spacingEdit, std::to_wstring(e.spacing).c_str());
        }
        g.updatingControls = false;
        InvalidateRect(g.window, &g.previewArea, FALSE);
    }

    void SelectEntry(int index)
    {
        g.selectedEntry = index;
        SendMessageW(g.list, LB_SETCURSEL, index, 0);
        UpdateControlsForSelection();
    }

    void ReloadAll(const std::wstring& selectUuid = L"")
    {
        LoadEntries();
        LoadApplied();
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
        if (sel >= static_cast<int>(g.entries.size()))
        {
            sel = static_cast<int>(g.entries.size()) - 1;
        }
        g.selectedEntry = sel;
        RefreshList();
        UpdateControlsForSelection();
    }

    // Preview rectangle of the monitor inside the preview area, aspect-correct.
    RECT FitMonitor()
    {
        const Monitor& m = g.monitors[g.currentMonitor];
        const int aw = g.previewArea.right - g.previewArea.left - S(16);
        const int ah = g.previewArea.bottom - g.previewArea.top - S(16);
        const double scale = std::min(static_cast<double>(aw) / m.width, static_cast<double>(ah) / m.height);
        const int w = static_cast<int>(m.width * scale), h = static_cast<int>(m.height * scale);
        const int x = g.previewArea.left + (g.previewArea.right - g.previewArea.left - w) / 2;
        const int y = g.previewArea.top + (g.previewArea.bottom - g.previewArea.top - h) / 2;
        return RECT{ x, y, x + w, y + h };
    }

    void Paint(HDC dc)
    {
        const int pw = g.previewArea.right - g.previewArea.left, ph = g.previewArea.bottom - g.previewArea.top;
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, pw, ph);
        HGDIOBJ oldBmp = SelectObject(mem, bmp);
        SetViewportOrgEx(mem, -g.previewArea.left, -g.previewArea.top, nullptr);

        HBRUSH bg = CreateSolidBrush(RGB(32, 34, 38));
        FillRect(mem, &g.previewArea, bg);
        DeleteObject(bg);

        g.monitorRect = FitMonitor();
        const Monitor& m = g.monitors[g.currentMonitor];
        HBRUSH screen = CreateSolidBrush(RGB(54, 58, 66));
        FillRect(mem, &g.monitorRect, screen);
        DeleteObject(screen);

        SelectObject(mem, g.font);
        SetBkMode(mem, TRANSPARENT);

        if (g.selectedEntry >= 0)
        {
            const Entry& e = g.entries[g.selectedEntry];
            Entry tmp = e;
            if (!e.custom)
            {
                tmp.zoneCount = CurrentZoneCount(e);
            }
            const int spacing = CurrentSpacing(e);
            auto rects = ZoneRects(tmp, m.width, m.height, spacing, true);
            const double sx = static_cast<double>(g.monitorRect.right - g.monitorRect.left) / m.width;
            const double sy = static_cast<double>(g.monitorRect.bottom - g.monitorRect.top) / m.height;

            HBRUSH zoneBrush = CreateSolidBrush(RGB(70, 130, 220));
            HPEN pen = CreatePen(PS_SOLID, 1, RGB(200, 225, 255));
            SelectObject(mem, pen);
            SelectObject(mem, zoneBrush);
            int number = 1;
            SetTextColor(mem, RGB(255, 255, 255));
            for (const auto& r : rects)
            {
                RECT d{ g.monitorRect.left + static_cast<int>(r.left * sx), g.monitorRect.top + static_cast<int>(r.top * sy),
                        g.monitorRect.left + static_cast<int>(r.right * sx), g.monitorRect.top + static_cast<int>(r.bottom * sy) };
                Rectangle(mem, d.left, d.top, d.right, d.bottom);
                DrawTextW(mem, std::to_wstring(number++).c_str(), -1, &d, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }
            DeleteObject(pen);
            DeleteObject(zoneBrush);

            if (rects.empty())
            {
                SetTextColor(mem, RGB(200, 200, 200));
                DrawTextW(mem, L"No zones", -1, &g.monitorRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }

            // Grid dividers: draw handles so it is clear they can be dragged.
            if (e.custom && e.isGrid)
            {
                HPEN handle = CreatePen(PS_DOT, 2, RGB(255, 200, 80));
                SelectObject(mem, handle);
                const auto& cp = (g.dragKind == 1) ? g.dragPct : e.colPct;
                const auto& rp = (g.dragKind == 2) ? g.dragPct : e.rowPct;
                int acc = 0;
                for (size_t i = 0; i + 1 < cp.size(); ++i)
                {
                    acc += cp[i];
                    const int x = g.monitorRect.left + static_cast<int>((g.monitorRect.right - g.monitorRect.left) * acc / 10000.0);
                    MoveToEx(mem, x, g.monitorRect.top, nullptr);
                    LineTo(mem, x, g.monitorRect.bottom);
                }
                acc = 0;
                for (size_t i = 0; i + 1 < rp.size(); ++i)
                {
                    acc += rp[i];
                    const int y = g.monitorRect.top + static_cast<int>((g.monitorRect.bottom - g.monitorRect.top) * acc / 10000.0);
                    MoveToEx(mem, g.monitorRect.left, y, nullptr);
                    LineTo(mem, g.monitorRect.right, y);
                }
                DeleteObject(handle);
            }
        }

        SetTextColor(mem, RGB(190, 195, 205));
        std::wstring caption = L"Monitor " + std::to_wstring(m.number) + L"  " + std::to_wstring(m.width) + L" x " + std::to_wstring(m.height);
        RECT cap{ g.previewArea.left + S(8), g.previewArea.top + S(4), g.previewArea.right, g.previewArea.top + S(24) };
        DrawTextW(mem, caption.c_str(), -1, &cap, DT_LEFT | DT_SINGLELINE);

        SetViewportOrgEx(mem, 0, 0, nullptr);
        BitBlt(dc, g.previewArea.left, g.previewArea.top, pw, ph, mem, 0, 0, SRCCOPY);
        SelectObject(mem, oldBmp);
        DeleteObject(bmp);
        DeleteDC(mem);
    }

    // Returns divider hit under the cursor: kind 1 = column, 2 = row (index = divider number).
    bool HitDivider(POINT pt, int& kind, int& index)
    {
        if (g.selectedEntry < 0 || !g.entries[g.selectedEntry].custom || !g.entries[g.selectedEntry].isGrid)
        {
            return false;
        }
        if (!PtInRect(&g.monitorRect, pt))
        {
            return false;
        }
        const Entry& e = g.entries[g.selectedEntry];
        const int tol = S(5);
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
        InvalidateRect(g.window, &g.previewArea, FALSE);
    }

    void CommitDrag()
    {
        const Entry& e = g.entries[g.selectedEntry];
        const bool col = g.dragKind == 1;
        const std::vector<int> pct = g.dragPct;
        g.dragKind = 0;
        EditCustom(e.uuid, [&](json::JsonObject& layout) {
            auto info = layout.GetNamedObject(L"info");
            info.SetNamedValue(col ? L"columns-percentage" : L"rows-percentage", PctArray(pct));
            layout.SetNamedValue(L"info", info);
            return true;
        });
        ReloadAll(e.uuid);
        SetStatus(L"Layout saved.");
    }

    void SwitchMonitor(int index)
    {
        g.currentMonitor = std::clamp(index, 0, static_cast<int>(g.monitors.size()) - 1);
        LoadApplied();
        RefreshList();
        InvalidateRect(g.window, &g.previewArea, FALSE);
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
        SetStatus(L"Created. Drag the orange dividers to resize, then Apply.");
    }

    void OnRename()
    {
        if (g.selectedEntry < 0 || !g.entries[g.selectedEntry].custom)
        {
            return;
        }
        const Entry e = g.entries[g.selectedEntry];
        std::wstring current = e.title.substr(wcslen(L"Custom: "));
        std::vector<Field> f{ { L"Name", current } };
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
        if (g.selectedEntry < 0 || !g.entries[g.selectedEntry].custom)
        {
            return;
        }
        const Entry e = g.entries[g.selectedEntry];
        if (MessageBoxW(g.window, (L"Delete \"" + e.title + L"\"?").c_str(), L"TidyTiles", MB_YESNO | MB_ICONQUESTION) != IDYES)
        {
            return;
        }
        DeleteCustom(e.uuid);
        g.selectedEntry = -1;
        ReloadAll();
    }

    HWND Add(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id = 0, DWORD ex = 0)
    {
        HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), g.window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(g.font), TRUE);
        return c;
    }

    void BuildUi()
    {
        Add(L"STATIC", L"Monitor", SS_LEFT, 12, 12, 250, 18);
        g.monitorCombo = Add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 12, 32, 250, 200, ID_MONITOR);
        for (const auto& m : g.monitors)
        {
            const std::wstring t = L"Monitor " + std::to_wstring(m.number) + L"  (" + std::to_wstring(m.width) + L" x " + std::to_wstring(m.height) + L")";
            SendMessageW(g.monitorCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(t.c_str()));
        }
        SendMessageW(g.monitorCombo, CB_SETCURSEL, g.currentMonitor, 0);

        Add(L"STATIC", L"Layouts   (● = in use on this monitor)", SS_LEFT, 12, 66, 250, 18);
        g.list = Add(L"LISTBOX", L"", LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP, 12, 86, 250, 330, ID_LIST, WS_EX_CLIENTEDGE);
        g.btnNew = Add(L"BUTTON", L"New grid...", BS_PUSHBUTTON | WS_TABSTOP, 12, 424, 120, 28, ID_NEW);
        g.btnRename = Add(L"BUTTON", L"Rename...", BS_PUSHBUTTON | WS_TABSTOP, 142, 424, 120, 28, ID_RENAME);
        g.btnDelete = Add(L"BUTTON", L"Delete", BS_PUSHBUTTON | WS_TABSTOP, 12, 458, 120, 28, ID_DELETE);

        Add(L"STATIC", L"Zones", SS_LEFT, 280, 424, 44, 20);
        g.zoneEdit = Add(L"EDIT", L"3", ES_NUMBER | ES_AUTOHSCROLL | WS_TABSTOP, 326, 421, 50, 24, ID_ZONES, WS_EX_CLIENTEDGE);
        g.zoneSpin = Add(UPDOWN_CLASSW, L"", UDS_SETBUDDYINT | UDS_ALIGNRIGHT | UDS_ARROWKEYS, 0, 0, 0, 0);
        SendMessageW(g.zoneSpin, UDM_SETBUDDY, reinterpret_cast<WPARAM>(g.zoneEdit), 0);
        SendMessageW(g.zoneSpin, UDM_SETRANGE32, 1, 128);
        g.spacingCheck = Add(L"BUTTON", L"Spacing", BS_AUTOCHECKBOX | WS_TABSTOP, 400, 422, 80, 22, ID_SPACING_CHECK);
        g.spacingEdit = Add(L"EDIT", L"16", ES_NUMBER | ES_AUTOHSCROLL | WS_TABSTOP, 484, 421, 50, 24, ID_SPACING, WS_EX_CLIENTEDGE);
        Add(L"STATIC", L"px", SS_LEFT, 540, 424, 24, 20);

        g.btnApply = Add(L"BUTTON", L"Apply to this monitor", BS_DEFPUSHBUTTON | WS_TABSTOP, 600, 418, 180, 34, ID_APPLY);
        Add(L"BUTTON", L"Close", BS_PUSHBUTTON | WS_TABSTOP, 690, 458, 90, 28, IDCANCEL);
        g.status = Add(L"STATIC", L"Select a layout, then Apply. Dividers of custom grids can be dragged.", SS_LEFT, 280, 462, 400, 22);

        g.previewArea = RECT{ S(276), S(12), S(792), S(408) };
    }

    LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
        case WM_COMMAND:
        {
            const int id = LOWORD(wp), code = HIWORD(wp);
            if (id == ID_LIST && code == LBN_SELCHANGE) { SelectEntry(static_cast<int>(SendMessageW(g.list, LB_GETCURSEL, 0, 0))); }
            else if (id == ID_LIST && code == LBN_DBLCLK) { ApplyToMonitor(); LoadApplied(); RefreshList(); }
            else if (id == ID_MONITOR && code == CBN_SELCHANGE) { SwitchMonitor(static_cast<int>(SendMessageW(g.monitorCombo, CB_GETCURSEL, 0, 0))); }
            else if ((id == ID_ZONES || id == ID_SPACING) && code == EN_CHANGE && !g.updatingControls) { InvalidateRect(hwnd, &g.previewArea, FALSE); }
            else if (id == ID_SPACING_CHECK && code == BN_CLICKED) { InvalidateRect(hwnd, &g.previewArea, FALSE); }
            else if (id == ID_APPLY) { ApplyToMonitor(); LoadApplied(); RefreshList(); }
            else if (id == ID_NEW) { OnNew(); }
            else if (id == ID_RENAME) { OnRename(); }
            else if (id == ID_DELETE) { OnDelete(); }
            else if (id == IDCANCEL) { DestroyWindow(hwnd); }
            return 0;
        }
        case WM_PAINT:
        {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            Paint(dc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
        {
            // Only erase outside the preview area (the preview is double buffered).
            HDC dc = reinterpret_cast<HDC>(wp);
            RECT rc;
            GetClientRect(hwnd, &rc);
            ExcludeClipRect(dc, g.previewArea.left, g.previewArea.top, g.previewArea.right, g.previewArea.bottom);
            FillRect(dc, &rc, reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1));
            return 1;
        }
        case WM_LBUTTONDOWN:
        {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            int kind = 0, index = 0;
            if (HitDivider(pt, kind, index))
            {
                g.dragKind = kind;
                g.dragIndex = index;
                g.dragPct = kind == 1 ? g.entries[g.selectedEntry].colPct : g.entries[g.selectedEntry].rowPct;
                SetCapture(hwnd);
            }
            return 0;
        }
        case WM_MOUSEMOVE:
        {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            if (g.dragKind != 0)
            {
                DragTo(pt);
            }
            else
            {
                int kind = 0, index = 0;
                SetCursor(LoadCursorW(nullptr, HitDivider(pt, kind, index) ? (kind == 1 ? IDC_SIZEWE : IDC_SIZENS) : IDC_ARROW));
            }
            return 0;
        }
        case WM_LBUTTONUP:
            if (g.dragKind != 0)
            {
                ReleaseCapture();
                CommitDrag();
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
        INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_STANDARD_CLASSES | ICC_UPDOWN_CLASS };
        InitCommonControlsEx(&icc);

        LoadMonitors();
        LoadEntries();

        WNDCLASSW wc{};
        wc.lpfnWndProc = WndProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(100));
        RegisterClassW(&wc);

        g.dpi = static_cast<int>(GetDpiForSystem());
        NONCLIENTMETRICSW ncm{ sizeof(ncm) };
        SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, g.dpi);
        g.font = CreateFontIndirectW(&ncm.lfMessageFont);

        RECT rc{ 0, 0, S(804), S(500) };
        const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
        AdjustWindowRectExForDpi(&rc, style, FALSE, 0, g.dpi);
        const int w = rc.right - rc.left, h = rc.bottom - rc.top;
        const Monitor& target = g.monitors[g.currentMonitor];
        // The core stores monitor coordinates in physical pixels; centre on the selected monitor.
        g.window = CreateWindowExW(WS_EX_APPWINDOW, kClass, L"TidyTiles - layouts", style,
                                   target.left + (target.width - w) / 2, target.top + (target.height - h) / 2, w, h,
                                   nullptr, nullptr, instance, nullptr);
        BuildUi();
        LoadApplied();
        RefreshList();
        // Pre-select the layout in use.
        for (size_t i = 0; i < g.entries.size(); ++i)
        {
            const Entry& e = g.entries[i];
            if (e.uuid == g.appliedUuid && (e.custom ? g.appliedType == L"custom" : e.type == g.appliedType))
            {
                g.selectedEntry = static_cast<int>(i);
            }
        }
        if (g.selectedEntry < 0 && !g.entries.empty())
        {
            g.selectedEntry = 0;
        }
        SendMessageW(g.list, LB_SETCURSEL, g.selectedEntry, 0);
        UpdateControlsForSelection();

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
            if (!IsDialogMessageW(g.window, &msg))
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        DeleteObject(g.font);
        return 0;
    }
}
