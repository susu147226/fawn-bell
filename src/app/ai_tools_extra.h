// ai_tools_extra.h - The assistant tools beyond the read/write basics:
// properties, folder compare, archive listing, disk usage, duplicates, web
// search / fetch, and the local memory / workflow stores. All run on a worker
// thread; none touches AppState.
#pragma once
#include "ai_tools.h"

#include <atomic>
#include <string>

namespace luling::app::ai {

ToolOutcome RunExtraTool(const std::string& name, const json::Value& args,
                         const std::atomic<bool>& cancelled);

}  // namespace luling::app::ai
