// window_switcher.h — The Ctrl+Tab window switcher's rules, without UI.
// With two or more windows open, holding Ctrl and pressing Tab moves to the
// next window in most-recently-used order (Shift goes back); releasing Ctrl
// switches to it and Esc keeps the current window. With one window Ctrl+Tab
// keeps switching tabs. window_switcher_ui.h shows it.
#pragma once
#include <windows.h>

#include <vector>

namespace luling::app {

// A snapshot of the windows, most recent (the one showing the switcher)
// first, taken when the switcher opens, and the selected one.
struct WindowSwitcherState {
    std::vector<HWND> order;
    int selected = -1;
    bool IsOpen() const noexcept { return selected >= 0; }
};

// Ctrl+Tab (dir > 0) or Ctrl+Shift+Tab (dir < 0). Closed: opens on `mru` with
// the next window selected (the last one for dir < 0), like Alt+Tab, when
// there are at least two windows. Open: moves the selection, wrapping around.
// True while the switcher is open.
bool StepWindowSwitcher(WindowSwitcherState& state, const std::vector<HWND>& mru, int dir);
// Selects a card directly (mouse). Out-of-range indexes are ignored.
void SelectWindowSwitcher(WindowSwitcherState& state, int index);
// Forgets windows that have closed since it opened (`alive` lists the open
// ones). The selection stays on its window, or moves to the next one when
// that closed (the one before it when it was the last); the switcher closes
// when the window showing it closed or fewer than two remain.
void PruneWindowSwitcher(WindowSwitcherState& state, const std::vector<HWND>& alive);
// Releasing Ctrl: the selected window, or nullptr when it is the current one
// or the switcher was not open. Closes the switcher.
HWND CommitWindowSwitcher(WindowSwitcherState& state);
void CancelWindowSwitcher(WindowSwitcherState& state);

}  // namespace luling::app
