// ai_tools_read.h - The read-only file tools (find_files, search_content,
// read_file). They need no AppState, so they run on a worker thread and can
// be exercised by luling_ai_tools_test without a window.
#pragma once
#include "ai_tools.h"

#include <atomic>
#include <string>

namespace luling::app::ai {

// find_files / search_content / read_file; any other name is unknown_tool.
ToolOutcome RunReadOnlyTool(const std::string& name, const json::Value& args,
                            const std::atomic<bool>& cancelled);

}  // namespace luling::app::ai
