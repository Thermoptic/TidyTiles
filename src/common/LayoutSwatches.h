#pragma once
// One colour per layout, shared by the layout editor and the zone overlay.
// By default templates (focus, columns, rows, grid, priority grid, blank) take the first six colours by
// position and custom layouts cycle through the rest; the user can override this per layout (LayoutColors.h).
struct LayoutSwatch
{
    unsigned char r, g, b;
    bool darkText;
};

inline constexpr int LayoutSwatchCount = 12;

inline const LayoutSwatch& LayoutSwatchAt(int i)
{
    static const LayoutSwatch table[LayoutSwatchCount] = {
        { 0xFF, 0xC2, 0x1A, true },  // yellow
        { 0xF2, 0x56, 0x23, true },  // orange
        { 0x2D, 0x5B, 0xFF, false }, // blue
        { 0x17, 0x17, 0x17, false }, // black
        { 0x4D, 0x4D, 0x4D, false }, // grey
        { 0xDE, 0xDE, 0xDE, true },  // light grey
        { 0x17, 0xA3, 0x98, true },  // teal
        { 0xE5, 0x32, 0x2D, false }, // red
        { 0x8A, 0x5C, 0xFF, false }, // violet
        { 0xFF, 0x6A, 0xA2, true },  // pink
        { 0x00, 0xA8, 0x6B, false }, // green
        { 0xC9, 0xB4, 0x8A, true },  // sand
    };
    return table[i < 0 ? 0 : (i >= LayoutSwatchCount ? LayoutSwatchCount - 1 : i)];
}

inline const wchar_t* LayoutSwatchName(int i)
{
    static const wchar_t* names[LayoutSwatchCount] = { L"Yellow", L"Orange", L"Blue", L"Black", L"Grey", L"Light grey", L"Teal", L"Red", L"Violet", L"Pink", L"Green", L"Sand" };
    return names[i < 0 ? 0 : (i >= LayoutSwatchCount ? LayoutSwatchCount - 1 : i)];
}

// Default colour for the layout at this position of the list.
inline const LayoutSwatch& LayoutSwatchOf(int entryIndex)
{
    return LayoutSwatchAt(entryIndex < 6 ? (entryIndex < 0 ? 0 : entryIndex) : 6 + ((entryIndex - 6) % 6));
}
