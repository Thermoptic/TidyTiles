#pragma once
// One colour per layout, shared by the layout editor and the zone overlay.
// Templates (focus, columns, rows, grid, priority grid, blank) by position, custom layouts cycle through the rest.
struct LayoutSwatch
{
    unsigned char r, g, b;
    bool darkText;
};

inline const LayoutSwatch& LayoutSwatchOf(int entryIndex)
{
    static const LayoutSwatch table[] = {
        { 0xFF, 0xC2, 0x1A, true },  // focus
        { 0xF2, 0x56, 0x23, true },  // columns
        { 0x2D, 0x5B, 0xFF, false }, // rows
        { 0x17, 0x17, 0x17, false }, // grid
        { 0x4D, 0x4D, 0x4D, false }, // priority grid
        { 0xDE, 0xDE, 0xDE, true },  // no zones
        { 0x17, 0xA3, 0x98, true },
        { 0xE5, 0x32, 0x2D, false },
        { 0x8A, 0x5C, 0xFF, false },
        { 0xFF, 0x6A, 0xA2, true },
        { 0x00, 0xA8, 0x6B, false },
        { 0xC9, 0xB4, 0x8A, true },
    };
    return table[entryIndex < 6 ? (entryIndex < 0 ? 0 : entryIndex) : 6 + ((entryIndex - 6) % 6)];
}
