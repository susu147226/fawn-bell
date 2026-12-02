// ai_tools_mcp.h - External MCP servers as assistant tools: discovery of the
// tools each enabled server advertises (ai_mcp_client.h), their OpenAI-shaped
// entries for the request, and the confirmed call for one tool.
#pragma once
#include "ai_tools.h"

#include <atomic>
#include <string>

namespace luling {
struct AppState;
}

namespace luling::app::ai {

// Re-scans the servers in ai.json on a worker thread when the list changed
// since the last scan. Cheap to call every turn; the current turn keeps the
// tools it was offered with.
void EnsureExternalMcpDiscovered();
// The cached external tools as OpenAI-shaped entries (empty when none).
json::Value ExternalMcpToolsForRequest();
// True for "mcp__<server>__<tool>".
bool IsMcpToolName(const std::string& name);
// Calls one external tool; the user confirms on a card first. Blocking —
// worker thread only.
ToolOutcome RunMcpTool(AppState& s, const std::string& full_id, const json::Value& args,
                       const std::atomic<bool>& cancelled);

}  // namespace luling::app::ai
