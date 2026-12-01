#pragma once
// pane_detach.h — Dragging a pane of a split out into a window of its own.
#include <windows.h>

namespace luling {
struct AppState;
}

namespace luling::app {

// Moves the pane at `slot` of the active layout out into a window of its own
// at the cursor; the split keeps the other panes. False when the layout has a
// single pane or the slot is out of range.
bool DetachPaneToWindow(AppState& s, int slot);

}  // namespace luling::app
