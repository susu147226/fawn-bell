#pragma once
// window_switcher_ui.h — The Ctrl+Tab window switcher on screen: cards for
// the open windows, the state machine in window_switcher.h, and the input it
// takes while open. From the second window on Ctrl+Tab opens it; with one
// window Ctrl+Tab keeps switching tabs. Rules only in window_switcher.h; the
// drawing is ui/window_switcher_view.h.
#include <windows.h>

namespace luling {
struct AppState;
}

namespace luling::app {

// A key-down of Tab with Ctrl held (Shift goes back). With two or more
// windows it starts the switcher or steps it; false when the key is
// something else or this is the only window (the tab strip keeps Ctrl+Tab).
bool HandleWindowSwitcherKey(AppState& s, WPARAM vk, LPARAM key_lparam);
// WndProc hook: true when the message was consumed by the open switcher.
bool WindowSwitcherMessage(AppState& s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

}  // namespace luling::app
