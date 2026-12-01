#include "pane_detach.h"

#include "app_internal.h"
#include "app_navigation.h"
#include "app_runtime.h"
#include "window_factory.h"

namespace luling::app {
namespace {

LayoutPreset PresetForCount(size_t n) {
    switch (n) {
    case 1: return LayoutPreset::Single;
    case 2: return LayoutPreset::TwoVertical;
    case 3: return LayoutPreset::Three;
    default: return LayoutPreset::FourGrid;
    }
}

}  // namespace

bool DetachPaneToWindow(AppState& s, int slot) {
    LayoutTab* layout = s.window_tabs.Active();
    if (!layout || layout->panes.size() < 2) return false;
    if (slot < 0 || slot >= static_cast<int>(layout->panes.size())) return false;
    if (!layout->panes[static_cast<size_t>(slot)]) return false;
    const Tab* view = layout->panes[static_cast<size_t>(slot)]->ActiveTab();
    const std::wstring path = view ? view->current_path : std::wstring();
    // The split keeps the rest.
    layout->panes.erase(layout->panes.begin() + slot);
    if (layout->target_index >= static_cast<int>(layout->panes.size())) layout->target_index = -1;
    if (layout->focused_index >= static_cast<int>(layout->panes.size()))
        layout->focused_index = static_cast<int>(layout->panes.size()) - 1;
    if (layout->focused_index < 0) layout->focused_index = 0;
    layout->layout = PresetForCount(layout->panes.size());
    RebuildLayoutRoot(*layout);
    BindCurrentLayout(s);
    RevalidateVisibleFolders(s);
    InvalidateRect(s.hwnd, nullptr, FALSE);

    POINT cursor{};
    GetCursorPos(&cursor);
    const float scale = s.scale > 0.0f ? s.scale : 1.0f;
    const LONG w = static_cast<LONG>(900.0f * scale);
    const LONG h = static_cast<LONG>(600.0f * scale);
    WindowInit init;
    init.path = path;
    init.rect = RECT{cursor.x - 120, cursor.y - 24, cursor.x - 120 + w, cursor.y - 24 + h};
    OpenLulingWindow(s, init);
    return true;
}

}  // namespace luling::app
