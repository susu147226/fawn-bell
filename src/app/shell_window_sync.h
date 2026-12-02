// shell_window_sync.h — Keeps ShellWindowRegistry in step with Luling's panes
// and carries out the shell's "select this item" requests (B站 #1 phase 2a).
#pragma once
#include "explorer_window_takeover.h"
#include "shell_window_plan.h"

namespace luling {
struct AppState;
namespace app { struct Tab; }

// After each frame: publishes the panes' folders when they changed (while
// Luling opens folders) and starts/stops the experimental Explorer window
// takeover with its setting. Never in shot or test runs.
void SyncShellWindows(AppState& s);
// WM_DESTROY: revokes every registration, stops the takeover.
void StopShellWindows(AppState& s);
// WM_SHELL_SELECT: brings the pane forward and selects the item.
void HandleShellSelect(AppState& s, const app::ShellSelectRequest& request);
// True when one of this window's panes owns `key`; the select request is
// routed to the window that does (multi-window).
bool WindowHasPaneKey(const AppState& s, uint64_t key);
// WM_EXPLORER_TAKEOVER: opens the source folder, then acknowledges the actual load.
void HandleExplorerTakeover(AppState& s, const app::ExplorerTakeoverRequest& request);
void CompleteExplorerNavigation(app::Tab& tab, uint64_t generation, bool success);
// After a successful Present: acknowledges the handoff whose folder and
// selection were already enumerated, so the Explorer source may close.
void CompleteExplorerPresentation(AppState& s);

} // namespace luling
