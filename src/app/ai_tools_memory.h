// ai_tools_memory.h - manage_memory / manage_workflows: the assistant's local
// notes and saved workflows, kept in %LOCALAPPDATA%\Luling\ai on this PC.
#pragma once
#include "ai_tools.h"

#include <string>

namespace luling::app::ai {

ToolOutcome RunMemoryTool(const std::string& name, const json::Value& args);

}  // namespace luling::app::ai
