// ai_tools_task.h - run_task: find files, file them into a folder (by month,
// year or kind), optionally zip them, in one undoable step after one
// confirmation card.
#pragma once
#include "ai_tools.h"

#include <atomic>
#include <string>

namespace luling {
struct AppState;
}

namespace luling::app::ai {

ToolOutcome RunTaskTool(AppState& s, const json::Value& args, const std::atomic<bool>& cancelled);

}  // namespace luling::app::ai
