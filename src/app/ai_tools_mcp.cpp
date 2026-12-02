// ai_tools_mcp.cpp - External MCP tools for 鹿铃助手 (ai_tools_mcp.h).
#include "ai_tools_mcp.h"

#include "ai_broker.h"
#include "ai_mcp_client.h"
#include "ai_settings.h"
#include "../common/json_value.h"

#include <windows.h>

#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace luling::app::ai {
namespace {

struct ExternalMcpState {
    std::mutex mu;
    std::string config_sig;
    bool discovering = false;
    std::vector<McpToolDef> tools;
    std::unordered_map<std::string, ExternalMcpServer> servers;
};

ExternalMcpState& State() {
    static ExternalMcpState state;
    return state;
}


std::string ConfigSignature(const std::vector<ExternalMcpServer>& servers) {
    std::string sig;
    for (const ExternalMcpServer& srv : servers) {
        if (!srv.enabled) continue;
        sig += srv.name + "|" + srv.transport + "|" + srv.command + "|" + srv.url + ";";
        for (const std::string& arg : srv.args) sig += arg + ",";
    }
    return sig;
}

}  // namespace

void EnsureExternalMcpDiscovered() {
    const Settings settings = LoadSettings();
    const std::vector<ExternalMcpServer>& servers = settings.assistant.mcp_servers;
    const std::string sig = ConfigSignature(servers);
    {
        std::lock_guard<std::mutex> lock(State().mu);
        if (sig.empty()) {
            State().config_sig.clear();
            State().tools.clear();
            State().servers.clear();
            return;
        }
        if (State().config_sig == sig || State().discovering) return;
        State().discovering = true;
    }
    std::thread([servers, sig]() {
        const std::atomic<bool> never_cancel{false};
        std::vector<McpToolDef> found;
        std::unordered_map<std::string, ExternalMcpServer> found_servers;
        for (const ExternalMcpServer& srv : servers) {
            if (!srv.enabled) continue;
            found_servers[srv.name] = srv;
            const McpListResult listed = ListMcpServerTools(srv, 5000, never_cancel);
            if (listed.ok)
                for (const McpToolDef& tool : listed.tools) found.push_back(tool);
        }
        ExternalMcpState& state = State();
        std::lock_guard<std::mutex> lock(state.mu);
        state.config_sig = sig;
        state.tools = std::move(found);
        state.servers = std::move(found_servers);
        state.discovering = false;
    }).detach();
}

json::Value ExternalMcpToolsForRequest() {
    ExternalMcpState& state = State();
    std::vector<McpToolDef> tools;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        tools = state.tools;
    }
    json::Value list = json::Value::Array();
    for (const McpToolDef& def : tools) {
        json::Value fn = json::Value::Object();
        fn.set("name", def.full_id);
        fn.set("description", def.description.empty()
                                    ? std::string("External MCP tool from ") + def.server_name + "."
                                    : def.description);
        fn.set("parameters", def.input_schema);
        json::Value tool = json::Value::Object();
        tool.set("type", "function");
        tool.set("function", std::move(fn));
        list.push(std::move(tool));
    }
    return list;
}

bool IsMcpToolName(const std::string& name) {
    return name.rfind("mcp__", 0) == 0;
}

ToolOutcome RunMcpTool(AppState& s, const std::string& full_id, const json::Value& args,
                       const std::atomic<bool>& cancelled) {
    ToolOutcome out;
    // "mcp__<server>__<tool>": the server id is what the card names.
    std::string server_name, tool_name;
    {
        ExternalMcpState& state = State();
        std::lock_guard<std::mutex> lock(state.mu);
        for (const McpToolDef& def : state.tools) {
            if (def.full_id == full_id) {
                server_name = def.server_name;
                tool_name = def.tool_name;
                break;
            }
        }
    }
    if (server_name.empty() || tool_name.empty()) {
        out.code = "unknown_tool";
        out.message = "That external tool is no longer offered; ask again after the server reconnects.";
        return out;
    }
    ExternalMcpServer server;
    {
        ExternalMcpState& state = State();
        std::lock_guard<std::mutex> lock(state.mu);
        const auto it = state.servers.find(server_name);
        if (it != state.servers.end()) server = it->second;
    }
    if (server.name.empty()) {
        out.code = "unknown_tool";
        out.message = "That external server is no longer configured.";
        return out;
    }
    if (!AiToolConfirm(s, L"运行外部工具？",
                       L"MCP 服务器「" + json::Wide(server_name) + L"」的工具「" + json::Wide(tool_name) +
                           L"」将在鹿铃之外执行，可能改动文件或访问网络。",
                       L"运行", {}, 3, false)) {
        out.code = "user_denied";
        out.message = "The user declined.";
        return out;
    }
    const McpCallResult result = CallMcpServerTool(server, tool_name, args, 120000, cancelled);
    if (!result.ok) {
        out.code = result.error_message.empty() ? "mcp_failed" : "mcp_failed";
        out.message = result.error_message.empty() ? "The external tool failed." : result.error_message;
        return out;
    }
    out.data = result.raw.is_object() ? result.raw : json::Value::Object();
    if (!result.text.empty()) out.data.set("text", result.text);
    out.ok = !result.is_error;
    if (result.is_error) {
        out.code = "mcp_tool_error";
        out.message = result.text.empty() ? "The external tool reported an error." : result.text;
    }
    return out;
}

}  // namespace luling::app::ai
