// TidyTiles - trimmed from PowerToys (MIT), Copyright (c) Microsoft Corporation.
// Names are intentionally different from PowerToys so both can run side by side.
// Keep in sync with the exit-event name in src/editor/TidyTiles.Editor/App.xaml.cs.
#pragma once

namespace CommonSharedConstants
{
    // Signalled (by the tray/hotkey) to open or close the layout editor.
    const wchar_t FANCY_ZONES_EDITOR_TOGGLE_EVENT[] = L"Local\\TidyTiles-ToggleEditorEvent-7c2f9a14-5b6e-4d0a-9d11-3a8e0f6b21c5";
    // Signalled (by the tray menu) to open the advanced WPF editor instead of the native one.
    const wchar_t ADVANCED_EDITOR_EVENT[] = L"Local\\TidyTiles-AdvancedEditorEvent-9d3e51b7-6c08-4e2f-a5b9-1f47c0d8e362";
    // Signalled to ask a running editor to close.
    const wchar_t FZE_EXIT_EVENT[] = L"Local\\TidyTiles-EditorExitEvent-0e4b7d62-91a3-4c58-b7f0-6d2c85e1a9f3";
    // Signalled by "TidyTiles.exe --settings" (and the editor's settings button) to open the settings window.
    const wchar_t SETTINGS_OPEN_EVENT[] = L"Local\\TidyTiles-OpenSettingsEvent-5a91d3e8-2c47-4f6b-a0d2-84b7c1e9f635";
    // Single-instance guard.
    const wchar_t INSTANCE_MUTEX[] = L"Local\\TidyTiles_InstanceMutex_b3d81c70-2f4e-4a96-8c15-e7a0495d6f21";
}
