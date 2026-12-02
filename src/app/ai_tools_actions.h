// ai_tools_actions.h - The assistant's view of Luling's own commands:
// find_actions searches a fixed catalog of the app's actions (navigation,
// views, tabs, panels and tools) and run_actions runs the ones it names.
#pragma once

#include "ai_tools.h"

namespace luling {
struct AppState;
}

namespace luling::app::ai {

bool IsActionTool(const std::string& name);
// find_actions: the catalog filtered by a query. UI thread (reads the user's
// shortcut overrides for the displayed keys).
ToolOutcome RunFindActions(AppState& s, const json::Value& args);
// run_actions: runs ids in order on the active window. UI thread only.
ToolOutcome RunRunActions(AppState& s, const json::Value& args);

}  // namespace luling::app::ai
