// ai_tools_cleanup.h - find_cleanup: what a folder holds that can be
// cleared (empty folders, 0-byte files, leftover temp files, duplicate
// copies). Read-only; deleting is the user's confirmation through
// delete_files, which recycles.
#pragma once

#include "ai_tools.h"

#include <atomic>

namespace luling::app::ai {

// Worker thread only; no AppState.
ToolOutcome RunFindCleanup(const json::Value& args, const std::atomic<bool>& cancelled);

}  // namespace luling::app::ai
