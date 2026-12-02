// ai_tools.h - The tools 鹿铃助手 may call, and the two read-only ones this
// version ships: get_state (the window's folder and selection) and
// list_folder (one folder's items). Ported in shape from the earlier implementation
// app/ai_tools*; the file-changing tools arrive with the actions layer.
#pragma once

#include "../common/json_value.h"

#include <atomic>
#include <string>
#include <windows.h>

namespace luling {
struct AppState;

namespace app::ai {

struct ToolOutcome {
    bool ok = false;
    json::Value data;            // the result object handed to the model
    std::string code;            // failure: a short machine name
    std::string message;         // failure: one line for the model
};

// The "tools" array sent with every request: the built-in ones plus the
// tools the configured external MCP servers advertise right now.
json::Value Tools();
// An absolute path, a drive (D:) or a known folder name ("Downloads", "下载").
bool ResolveFolderPath(const std::wstring& raw, std::wstring& out);
// The step card's words for a call ("读取文件夹", "查看当前窗口").
std::wstring ToolTitle(const std::string& name);

// get_state reads AppState, so it runs on the UI thread.
bool ToolNeedsUiThread(const std::string& name);
ToolOutcome RunToolOnUi(AppState& s, const std::string& name, const json::Value& args);
// Everything else runs on a worker thread; the file-changing tools below
// hand their UI work (confirmation cards, navigation) to the window through
// the broker's UI message, the same way MCP clients do.
ToolOutcome RunToolOnWorker(AppState& s, const std::string& name, const json::Value& args,
                            const std::atomic<bool>& cancelled);

// The file-changing and window tools the MCP broker already runs
// (ai_broker.cpp): reveal, open_tab, list_tabs, get_settings, set_setting,
// copy_files, move_files, create_folder, undo_last. The in-app assistant uses
// the same implementations, with its own name on the confirmation cards.
ToolOutcome RunToolAction(AppState& s, const std::string& name, const json::Value& args);

} // namespace app::ai
} // namespace luling
