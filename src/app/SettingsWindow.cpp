// Native settings window. To add a setting: add a row to kBools / kColors / kHotkeys below.
// The key names and defaults must match src/core/Settings.cpp and Settings.h.
#include "pch.h"
#include "SettingsWindow.h"

#include <commctrl.h>
#include <commdlg.h>
#include <regex>
#include <vector>

#include <common/SettingsAPI/settings_objects.h>
#include <common/utils/json.h>
#include <common/logger/logger.h>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")

namespace
{
    constexpr wchar_t kClass[] = L"TidyTiles_SettingsWindow";
    constexpr wchar_t kModuleName[] = L"FancyZones";

    struct BoolRow
    {
        const wchar_t* key;
        const wchar_t* label;
        bool defaultValue;
        HWND control = nullptr;
    };

    struct ColorRow
    {
        const wchar_t* key;
        const wchar_t* label;
        const wchar_t* defaultValue;
        HWND edit = nullptr;
        HWND button = nullptr;
    };

    struct HotkeyRow
    {
        const wchar_t* key;
        const wchar_t* label;
        bool win, ctrl, alt, shift;
        UINT vk;
        HWND chk[4] = {};
        HWND keyEdit = nullptr;
        UINT currentVk = 0;
    };

    // Left column first, then right column (see Layout()).
    BoolRow kBools[] = {
        { L"fancyzones_shiftDrag", L"Hold Shift while dragging to show zones", true },
        { L"fancyzones_mouseSwitch", L"Use a non-primary mouse button to toggle zones", false },
        { L"fancyzones_overrideSnapHotkeys", L"Override Windows Snap (Win + arrows)", false },
        { L"fancyzones_moveWindowAcrossMonitors", L"Move windows between monitors with Win + arrows", false },
        { L"fancyzones_moveWindowsBasedOnPosition", L"Move windows based on their position", false },
        { L"fancyzones_restoreSize", L"Restore window size when unsnapped", false },
        { L"fancyzones_quickLayoutSwitch", L"Enable quick layout switch hotkeys", true },
        { L"fancyzones_mouseWheelLayoutSwitch", L"Scroll the mouse wheel while dragging to switch layout", true },
        { L"fancyzones_flashZonesOnQuickSwitch", L"Flash zones when switching layout", true },
        { L"fancyzones_windowSwitching", L"Switch windows in a zone with the tab hotkeys", true },
        { L"fancyzones_displayOrWorkAreaChange_moveWindows", L"Keep windows in zones when screen layout changes", true },
        { L"fancyzones_zoneSetChange_moveWindows", L"Move windows when the layout changes", false },
        { L"fancyzones_appLastZone_moveWindows", L"Move new windows to their last known zone", false },
        { L"fancyzones_openWindowOnActiveMonitor", L"Open new windows on the active monitor", false },
        { L"fancyzones_show_on_all_monitors", L"Show zones on all monitors while dragging", false },
        { L"fancyzones_span_zones_across_monitors", L"Allow zones to span across monitors", false },
        { L"fancyzones_makeDraggedWindowTransparent", L"Make dragged window transparent", true },
        { L"fancyzones_showZoneNumber", L"Show zone numbers", true },
        { L"fancyzones_systemTheme", L"Use system colors for zones", true },
    };

    ColorRow kColors[] = {
        { L"fancyzones_zoneColor", L"Zone color", L"#AACDFF" },
        { L"fancyzones_zoneBorderColor", L"Zone border color", L"#FFFFFF" },
        { L"fancyzones_zoneHighlightColor", L"Highlight color", L"#008CFF" },
        { L"fancyzones_zoneNumberColor", L"Number color", L"#000000" },
    };

    HotkeyRow kHotkeys[] = {
        { L"fancyzones_editor_hotkey", L"Open editor", true, false, false, true, VK_OEM_3 },
        { L"fancyzones_nextTab_hotkey", L"Next window in zone", true, false, false, false, VK_NEXT },
        { L"fancyzones_prevTab_hotkey", L"Previous window in zone", true, false, false, false, VK_PRIOR },
    };

    constexpr wchar_t kOpacityKey[] = L"fancyzones_highlight_opacity";
    constexpr int kOpacityDefault = 50;

    constexpr int ID_SAVE = 1001;
    constexpr int ID_CLOSE = 1002;
    constexpr int ID_COLOR_BASE = 1100;
    constexpr int ID_OPACITY = 1200;

    struct Ui
    {
        HWND window = nullptr;
        HFONT font = nullptr;
        HWND opacity = nullptr;
        HWND opacityValue = nullptr;
        int dpi = 96;
    } ui;

    int S(int v)
    {
        return MulDiv(v, ui.dpi, 96);
    }

    // ---- settings.json access ------------------------------------------------------------------

    std::wstring SettingsPath()
    {
        return PTSettingsHelper::get_module_save_file_location(kModuleName);
    }

    json::JsonObject Properties(const json::JsonObject& root)
    {
        return root.HasKey(L"properties") ? root.GetNamedObject(L"properties") : json::JsonObject{};
    }

    bool ReadBool(const json::JsonObject& props, const wchar_t* key, bool def)
    {
        try
        {
            if (props.HasKey(key))
            {
                auto o = props.GetNamedObject(key);
                if (o.HasKey(L"value"))
                {
                    return o.GetNamedBoolean(L"value");
                }
            }
        }
        catch (...)
        {
        }
        return def;
    }

    std::wstring ReadString(const json::JsonObject& props, const wchar_t* key, const wchar_t* def)
    {
        try
        {
            if (props.HasKey(key))
            {
                auto o = props.GetNamedObject(key);
                if (o.HasKey(L"value"))
                {
                    return o.GetNamedString(L"value").c_str();
                }
            }
        }
        catch (...)
        {
        }
        return def;
    }

    int ReadInt(const json::JsonObject& props, const wchar_t* key, int def)
    {
        try
        {
            if (props.HasKey(key))
            {
                auto o = props.GetNamedObject(key);
                if (o.HasKey(L"value"))
                {
                    return static_cast<int>(o.GetNamedNumber(L"value"));
                }
            }
        }
        catch (...)
        {
        }
        return def;
    }

    // Replaces only the "value" member so unknown members written by other tools survive.
    void WriteValue(json::JsonObject& props, const wchar_t* key, const winrt::Windows::Data::Json::IJsonValue& value)
    {
        json::JsonObject entry = props.HasKey(key) ? props.GetNamedObject(key) : json::JsonObject{};
        entry.SetNamedValue(L"value", value);
        props.SetNamedValue(key, entry);
    }

    // ---- hotkey control ------------------------------------------------------------------------

    std::wstring KeyName(UINT vk)
    {
        if (vk == 0)
        {
            return L"";
        }
        UINT scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
        LONG lparam = static_cast<LONG>(scan << 16);
        switch (vk)
        {
        case VK_PRIOR: case VK_NEXT: case VK_END: case VK_HOME: case VK_LEFT: case VK_UP:
        case VK_RIGHT: case VK_DOWN: case VK_INSERT: case VK_DELETE:
            lparam |= (1 << 24); // extended key
            break;
        }
        wchar_t name[64] = {};
        if (GetKeyNameTextW(lparam, name, 64) > 0)
        {
            return name;
        }
        return L"VK " + std::to_wstring(vk);
    }

    LRESULT CALLBACK HotkeyEditProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR data)
    {
        auto* row = reinterpret_cast<HotkeyRow*>(data);
        switch (msg)
        {
        case WM_GETDLGCODE:
            return DLGC_WANTARROWS | DLGC_WANTCHARS;
        case WM_CHAR:
            return 0;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            switch (wparam)
            {
            case VK_SHIFT: case VK_CONTROL: case VK_MENU: case VK_LWIN: case VK_RWIN: case VK_TAB:
            case VK_CAPITAL: case VK_ESCAPE:
                return DefSubclassProc(hwnd, msg, wparam, lparam);
            }
            row->currentVk = static_cast<UINT>(wparam);
            SetWindowTextW(hwnd, KeyName(row->currentVk).c_str());
            return 0;
        case WM_KEYUP:
        case WM_SYSKEYUP:
        case WM_SYSCHAR:
            return 0;
        }
        return DefSubclassProc(hwnd, msg, wparam, lparam);
    }

    // ---- load / save ---------------------------------------------------------------------------

    void LoadIntoControls()
    {
        auto root = json::from_file(SettingsPath());
        json::JsonObject props = root ? Properties(*root) : json::JsonObject{};

        for (auto& r : kBools)
        {
            SendMessageW(r.control, BM_SETCHECK, ReadBool(props, r.key, r.defaultValue) ? BST_CHECKED : BST_UNCHECKED, 0);
        }
        for (auto& r : kColors)
        {
            SetWindowTextW(r.edit, ReadString(props, r.key, r.defaultValue).c_str());
        }
        SendMessageW(ui.opacity, TBM_SETPOS, TRUE, ReadInt(props, kOpacityKey, kOpacityDefault));
        SetWindowTextW(ui.opacityValue, std::to_wstring(ReadInt(props, kOpacityKey, kOpacityDefault)).c_str());

        for (auto& r : kHotkeys)
        {
            bool win = r.win, ctrl = r.ctrl, alt = r.alt, shift = r.shift;
            UINT vk = r.vk;
            try
            {
                if (props.HasKey(r.key))
                {
                    auto hk = PowerToysSettings::HotkeyObject::from_json(props.GetNamedObject(r.key).GetNamedObject(L"value"));
                    win = hk.win_pressed();
                    ctrl = hk.ctrl_pressed();
                    alt = hk.alt_pressed();
                    shift = hk.shift_pressed();
                    vk = hk.get_code();
                }
            }
            catch (...)
            {
            }
            const bool mods[4] = { win, ctrl, alt, shift };
            for (int i = 0; i < 4; ++i)
            {
                SendMessageW(r.chk[i], BM_SETCHECK, mods[i] ? BST_CHECKED : BST_UNCHECKED, 0);
            }
            r.currentVk = vk;
            SetWindowTextW(r.keyEdit, KeyName(vk).c_str());
        }
    }

    bool IsValidColor(const std::wstring& s)
    {
        static const std::wregex re(L"^#[0-9A-Fa-f]{6}$");
        return std::regex_match(s, re);
    }

    bool SaveFromControls()
    {
        // Validate first so nothing is half-written.
        for (auto& r : kColors)
        {
            wchar_t text[32] = {};
            GetWindowTextW(r.edit, text, 32);
            if (!IsValidColor(text))
            {
                MessageBoxW(ui.window, (std::wstring(r.label) + L" must look like #RRGGBB.").c_str(), L"TidyTiles", MB_OK | MB_ICONWARNING);
                SetFocus(r.edit);
                return false;
            }
        }
        for (auto& r : kHotkeys)
        {
            if (r.currentVk == 0)
            {
                MessageBoxW(ui.window, (std::wstring(L"Press a key for \"") + r.label + L"\".").c_str(), L"TidyTiles", MB_OK | MB_ICONWARNING);
                SetFocus(r.keyEdit);
                return false;
            }
        }

        auto existing = json::from_file(SettingsPath());
        json::JsonObject root = existing ? *existing : json::JsonObject{};
        if (!root.HasKey(L"name"))
        {
            root.SetNamedValue(L"name", json::value(std::wstring_view(kModuleName)));
        }
        if (!root.HasKey(L"version"))
        {
            root.SetNamedValue(L"version", json::value(L"1.0"));
        }
        json::JsonObject props = Properties(root);

        for (auto& r : kBools)
        {
            WriteValue(props, r.key, json::value(SendMessageW(r.control, BM_GETCHECK, 0, 0) == BST_CHECKED));
        }
        for (auto& r : kColors)
        {
            wchar_t text[32] = {};
            GetWindowTextW(r.edit, text, 32);
            std::wstring upper = text;
            for (auto& c : upper)
            {
                c = static_cast<wchar_t>(towupper(c));
            }
            WriteValue(props, r.key, json::value(upper));
        }
        WriteValue(props, kOpacityKey, json::value(static_cast<int>(SendMessageW(ui.opacity, TBM_GETPOS, 0, 0))));

        for (auto& r : kHotkeys)
        {
            auto hk = PowerToysSettings::HotkeyObject::from_settings(
                SendMessageW(r.chk[0], BM_GETCHECK, 0, 0) == BST_CHECKED,
                SendMessageW(r.chk[1], BM_GETCHECK, 0, 0) == BST_CHECKED,
                SendMessageW(r.chk[2], BM_GETCHECK, 0, 0) == BST_CHECKED,
                SendMessageW(r.chk[3], BM_GETCHECK, 0, 0) == BST_CHECKED,
                r.currentVk);
            WriteValue(props, r.key, hk.get_json());
        }

        root.SetNamedValue(L"properties", props);
        json::to_file(SettingsPath(), root);
        return true;
    }

    // ---- window construction -------------------------------------------------------------------

    HWND Add(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id = 0, DWORD exStyle = 0)
    {
        return CreateWindowExW(exStyle, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), ui.window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    }

    void Heading(const wchar_t* text, int x, int y)
    {
        HWND h = Add(L"STATIC", text, SS_LEFT, x, y, 300, 18);
        // Bold heading font is created lazily from the base font.
        static HFONT bold = nullptr;
        if (!bold)
        {
            LOGFONTW lf{};
            GetObjectW(ui.font, sizeof(lf), &lf);
            lf.lfWeight = FW_SEMIBOLD;
            bold = CreateFontIndirectW(&lf);
        }
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(bold), TRUE);
    }

    void BuildControls()
    {
        const int colX[2] = { 16, 360 };
        const int perCol = (static_cast<int>(std::size(kBools)) + 1) / 2;

        Heading(L"Behavior", 16, 12);
        for (size_t i = 0; i < std::size(kBools); ++i)
        {
            const int col = static_cast<int>(i) / perCol;
            const int row = static_cast<int>(i) % perCol;
            kBools[i].control = Add(L"BUTTON", kBools[i].label, BS_AUTOCHECKBOX | WS_TABSTOP, colX[col], 36 + row * 24, 330, 22);
        }

        const int appearanceY = 36 + perCol * 24 + 16;
        Heading(L"Appearance", 16, appearanceY);
        for (size_t i = 0; i < std::size(kColors); ++i)
        {
            const int y = appearanceY + 26 + static_cast<int>(i) * 30;
            Add(L"STATIC", kColors[i].label, SS_LEFT, 16, y + 3, 130, 20);
            kColors[i].edit = Add(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, 150, y, 90, 24, 0, WS_EX_CLIENTEDGE);
            SendMessageW(kColors[i].edit, EM_SETLIMITTEXT, 7, 0);
            kColors[i].button = Add(L"BUTTON", L"...", BS_PUSHBUTTON | WS_TABSTOP, 246, y, 32, 24, ID_COLOR_BASE + static_cast<int>(i));
        }
        Add(L"STATIC", L"Highlight opacity", SS_LEFT, 360, appearanceY + 29, 130, 20);
        ui.opacity = Add(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS | WS_TABSTOP, 490, appearanceY + 24, 150, 30, ID_OPACITY);
        SendMessageW(ui.opacity, TBM_SETRANGE, TRUE, MAKELONG(0, 100));
        SendMessageW(ui.opacity, TBM_SETTICFREQ, 25, 0);
        ui.opacityValue = Add(L"STATIC", L"50", SS_LEFT, 646, appearanceY + 29, 40, 20);

        const int hotkeyY = appearanceY + 26 + static_cast<int>(std::size(kColors)) * 30 + 12;
        Heading(L"Hotkeys", 16, hotkeyY);
        static const wchar_t* modNames[4] = { L"Win", L"Ctrl", L"Alt", L"Shift" };
        for (size_t i = 0; i < std::size(kHotkeys); ++i)
        {
            const int y = hotkeyY + 26 + static_cast<int>(i) * 32;
            Add(L"STATIC", kHotkeys[i].label, SS_LEFT, 16, y + 3, 170, 20);
            for (int m = 0; m < 4; ++m)
            {
                kHotkeys[i].chk[m] = Add(L"BUTTON", modNames[m], BS_AUTOCHECKBOX | WS_TABSTOP, 190 + m * 62, y, 60, 24);
            }
            kHotkeys[i].keyEdit = Add(L"EDIT", L"", ES_READONLY | ES_CENTER | WS_TABSTOP, 450, y, 110, 24, 0, WS_EX_CLIENTEDGE);
            SetWindowSubclass(kHotkeys[i].keyEdit, HotkeyEditProc, 1, reinterpret_cast<DWORD_PTR>(&kHotkeys[i]));
        }

        const int buttonsY = hotkeyY + 26 + static_cast<int>(std::size(kHotkeys)) * 32 + 14;
        Add(L"BUTTON", L"Save", BS_DEFPUSHBUTTON | WS_TABSTOP, 480, buttonsY, 100, 28, ID_SAVE);
        Add(L"BUTTON", L"Close", BS_PUSHBUTTON | WS_TABSTOP, 590, buttonsY, 100, 28, ID_CLOSE);
        Add(L"STATIC", L"Changes apply immediately after Save. Layouts are edited in the layout editor.", SS_LEFT, 16, buttonsY + 6, 440, 20);

        EnumChildWindows(ui.window, [](HWND child, LPARAM font) -> BOOL {
            // Keep the bold headings: they already have their own font.
            if (SendMessageW(child, WM_GETFONT, 0, 0) == 0)
            {
                SendMessageW(child, WM_SETFONT, font, TRUE);
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(ui.font));

        RECT rc{ 0, 0, S(706), S(buttonsY + 44) };
        AdjustWindowRectExForDpi(&rc, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE, 0, ui.dpi);
        SetWindowPos(ui.window, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top, SWP_NOMOVE | SWP_NOZORDER);
    }

    void PickColor(int index)
    {
        wchar_t text[32] = {};
        GetWindowTextW(kColors[index].edit, text, 32);
        COLORREF initial = RGB(255, 255, 255);
        if (IsValidColor(text))
        {
            initial = RGB(std::stoi(std::wstring(text + 1, 2), nullptr, 16), std::stoi(std::wstring(text + 3, 2), nullptr, 16), std::stoi(std::wstring(text + 5, 2), nullptr, 16));
        }
        static COLORREF custom[16] = {};
        CHOOSECOLORW cc{ sizeof(cc) };
        cc.hwndOwner = ui.window;
        cc.rgbResult = initial;
        cc.lpCustColors = custom;
        cc.Flags = CC_RGBINIT | CC_FULLOPEN;
        if (ChooseColorW(&cc))
        {
            wchar_t out[16];
            swprintf_s(out, L"#%02X%02X%02X", GetRValue(cc.rgbResult), GetGValue(cc.rgbResult), GetBValue(cc.rgbResult));
            SetWindowTextW(kColors[index].edit, out);
        }
    }

    LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
    {
        switch (msg)
        {
        case WM_COMMAND:
        {
            const int id = LOWORD(wparam);
            if (id == ID_SAVE || id == IDOK)
            {
                if (SaveFromControls())
                {
                    DestroyWindow(hwnd);
                }
            }
            else if (id == ID_CLOSE || id == IDCANCEL)
            {
                DestroyWindow(hwnd);
            }
            else if (id >= ID_COLOR_BASE && id < ID_COLOR_BASE + static_cast<int>(std::size(kColors)))
            {
                PickColor(id - ID_COLOR_BASE);
            }
            return 0;
        }
        case WM_HSCROLL:
            if (reinterpret_cast<HWND>(lparam) == ui.opacity)
            {
                SetWindowTextW(ui.opacityValue, std::to_wstring(SendMessageW(ui.opacity, TBM_GETPOS, 0, 0)).c_str());
            }
            return 0;
        case WM_DESTROY:
            if (ui.font)
            {
                DeleteObject(ui.font);
            }
            ui = Ui{};
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
}

namespace SettingsWindow
{
    void Show(HINSTANCE instance)
    {
        if (ui.window)
        {
            ShowWindow(ui.window, SW_RESTORE);
            SetForegroundWindow(ui.window);
            return;
        }

        INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES };
        InitCommonControlsEx(&icc);

        static bool registered = false;
        if (!registered)
        {
            WNDCLASSW wc{};
            wc.lpfnWndProc = WndProc;
            wc.hInstance = instance;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
            wc.lpszClassName = kClass;
            RegisterClassW(&wc);
            registered = true;
        }

        ui.dpi = static_cast<int>(GetDpiForSystem());
        NONCLIENTMETRICSW ncm{ sizeof(ncm) };
        SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, ui.dpi);
        ui.font = CreateFontIndirectW(&ncm.lfMessageFont);

        ui.window = CreateWindowExW(0, kClass, L"TidyTiles settings", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                                    CW_USEDEFAULT, CW_USEDEFAULT, 800, 700, nullptr, nullptr, instance, nullptr);
        BuildControls();
        LoadIntoControls();

        RECT wr;
        GetWindowRect(ui.window, &wr);
        const int w = wr.right - wr.left, h = wr.bottom - wr.top;
        SetWindowPos(ui.window, nullptr, (GetSystemMetrics(SM_CXSCREEN) - w) / 2, (GetSystemMetrics(SM_CYSCREEN) - h) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
        ShowWindow(ui.window, SW_SHOW);
        SetForegroundWindow(ui.window);
    }

    bool HandleMessage(MSG* msg)
    {
        return ui.window != nullptr && IsDialogMessageW(ui.window, msg);
    }
}
