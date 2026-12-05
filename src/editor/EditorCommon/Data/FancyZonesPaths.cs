// Copyright (c) Microsoft Corporation
// The Microsoft Corporation licenses this file to you under the MIT license.
// See the LICENSE file in the project root for more information.

using System;
using System.IO;

namespace FancyZonesEditorCommon.Data;

/// <summary>
/// Provides paths to FancyZones configuration files.
/// </summary>
public static class FancyZonesPaths
{
    // Portable: data lives in "<exe folder>/config". The editor sits in "<exe folder>/editor", so the
    // config folder is a sibling. TidyTiles passes the real folder with --config "<path>" (needed when
    // it had to fall back to %LOCALAPPDATA%/TidyTiles because the exe folder is read-only).
    private static string dataPath = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", "config"));

    public static string ConfigFolder => dataPath;

    public static void SetConfigFolder(string path)
    {
        if (!string.IsNullOrWhiteSpace(path))
        {
            dataPath = path;
        }
    }

    private static string DataPath => dataPath;

    public static string AppliedLayouts => Path.Combine(DataPath, "applied-layouts.json");

    public static string CustomLayouts => Path.Combine(DataPath, "custom-layouts.json");

    public static string LayoutTemplates => Path.Combine(DataPath, "layout-templates.json");

    public static string LayoutHotkeys => Path.Combine(DataPath, "layout-hotkeys.json");

    public static string EditorParameters => Path.Combine(DataPath, "editor-parameters.json");

    public static string DefaultLayouts => Path.Combine(DataPath, "default-layouts.json");
}
