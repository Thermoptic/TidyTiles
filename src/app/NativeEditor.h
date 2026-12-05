// Native layout editor (TidyTiles.exe --editor). Replaces the WPF editor for everyday use:
// pick a layout per monitor, tweak template zone count/spacing, create grid layouts, drag
// grid dividers, rename and delete custom layouts. The WPF editor stays available as the
// "advanced editor" for merging/splitting cells and canvas layouts.
#pragma once
#include <windows.h>

namespace NativeEditor
{
    // Blocks until the window is closed. Reads editor-parameters.json written by the core.
    int Run(HINSTANCE instance);
}
