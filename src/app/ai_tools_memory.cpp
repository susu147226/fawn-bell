#include "ai_tools_memory.h"

#include "session.h"
#include "../common/json_value.h"
#include "../common/utf8_file.h"

#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

namespace luling::app::ai {
namespace {

std::mutex g_store_mutex;

std::wstring StorePath(const wchar_t* file) {
    const std::wstring dir = GetLulingDataDir();
    if (dir.empty()) return {};
    return dir + L"\\ai\\" + file;
}

bool LoadItems(const std::wstring& path, std::vector<json::Value>& items) {
    items.clear();
    std::wstring text;
    if (!ReadUtf8File(path, text) || text.empty()) return true;  // first use: empty store
    json::Value root;
    if (!json::Parse(json::Utf8(text), root) || !root.is_object()) return false;
    if (const json::Value* list = root.find("items"); list && list->is_array())
        for (const json::Value& item : list->items()) items.push_back(item);
    return true;
}

bool SaveItems(const std::wstring& path, const std::vector<json::Value>& items) {
    const size_t cut = path.find_last_of(L'\\');
    if (cut != std::wstring::npos) CreateDirectoryW(path.substr(0, cut).c_str(), nullptr);
    json::Value root = json::Value::Object();
    json::Value list = json::Value::Array();
    for (const json::Value& item : items) list.push(item);
    root.set("items", std::move(list));
    return WriteUtf8FileAtomic(path, json::Wide(json::Serialize(root)));
}

std::string Today() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char buf[16];
    sprintf_s(buf, "%04u-%02u-%02u", st.wYear, st.wMonth, st.wDay);
    return buf;
}

ToolOutcome RunMemory(const json::Value& args) {
    ToolOutcome out;
    const std::string action = args.get_string("action");
    const std::wstring path = StorePath(L"memory.json");
    if (path.empty()) {
        out.code = "no_store";
        out.message = "Luling's data folder is unavailable.";
        return out;
    }
    std::lock_guard<std::mutex> lock(g_store_mutex);
    std::vector<json::Value> items;
    if (!LoadItems(path, items)) {
        out.code = "store_unreadable";
        out.message = "The memory file could not be read.";
        return out;
    }
    if (action == "list") {
        out.data = json::Value::Object();
        json::Value list = json::Value::Array();
        for (const json::Value& item : items) list.push(item);
        out.data.set("items", std::move(list));
        out.data.set("count", static_cast<int64_t>(items.size()));
        out.ok = true;
        return out;
    }
    if (action == "add") {
        const std::string text = args.get_string("text");
        if (text.empty()) {
            out.code = "no_text";
            out.message = "No memory text was given.";
            return out;
        }
        for (const json::Value& item : items) {
            if (item.get_string("text") == text) {
                out.data = json::Value::Object();
                out.data.set("duplicate", true);
                out.data.set("id", item.find("id") ? item.find("id")->as_number() : 0.0);
                out.ok = true;
                return out;
            }
        }
        int64_t next = 1;
        for (const json::Value& item : items)
            if (const json::Value* id = item.find("id"))
                next = (std::max)(next, static_cast<int64_t>(id->as_number()) + 1);
        json::Value entry = json::Value::Object();
        entry.set("id", next);
        entry.set("text", text);
        entry.set("created", Today());
        items.push_back(entry);
        if (!SaveItems(path, items)) {
            out.code = "store_write_failed";
            out.message = "The memory file could not be written.";
            return out;
        }
        out.data = json::Value::Object();
        out.data.set("id", next);
        out.data.set("count", static_cast<int64_t>(items.size()));
        out.ok = true;
        return out;
    }
    if (action == "remove") {
        const std::string id = args.get_string("id");
        if (id.empty()) {
            out.code = "no_id";
            out.message = "Give the memory id or a keyword to forget.";
            return out;
        }
        const std::string needle = id;
        size_t removed = 0;
        items.erase(std::remove_if(items.begin(), items.end(), [&](const json::Value& item) {
            bool match = item.get_string("text").find(needle) != std::string::npos;
            if (const json::Value* stored = item.find("id"))
                match = match || (static_cast<int64_t>(stored->as_number()) == atoll(needle.c_str()));
            if (match) ++removed;
            return match;
        }), items.end());
        if (!removed) {
            out.code = "not_found";
            out.message = "No memory matches that id or keyword.";
            return out;
        }
        if (!SaveItems(path, items)) {
            out.code = "store_write_failed";
            out.message = "The memory file could not be written.";
            return out;
        }
        out.data = json::Value::Object();
        out.data.set("removed", static_cast<int64_t>(removed));
        out.data.set("count", static_cast<int64_t>(items.size()));
        out.ok = true;
        return out;
    }
    if (action == "clear") {
        items.clear();
        if (!SaveItems(path, items)) {
            out.code = "store_write_failed";
            out.message = "The memory file could not be written.";
            return out;
        }
        out.data = json::Value::Object();
        out.data.set("count", 0);
        out.ok = true;
        return out;
    }
    out.code = "bad_action";
    out.message = "Unknown action; use list, add, remove or clear.";
    return out;
}

ToolOutcome RunWorkflows(const json::Value& args) {
    ToolOutcome out;
    const std::string action = args.get_string("action");
    const std::wstring path = StorePath(L"workflows.json");
    if (path.empty()) {
        out.code = "no_store";
        out.message = "Luling's data folder is unavailable.";
        return out;
    }
    std::lock_guard<std::mutex> lock(g_store_mutex);
    std::vector<json::Value> items;
    if (!LoadItems(path, items)) {
        out.code = "store_unreadable";
        out.message = "The workflow file could not be read.";
        return out;
    }
    if (action == "list") {
        out.data = json::Value::Object();
        json::Value list = json::Value::Array();
        for (const json::Value& item : items) list.push(item);
        out.data.set("items", std::move(list));
        out.data.set("count", static_cast<int64_t>(items.size()));
        out.ok = true;
        return out;
    }
    if (action == "save") {
        const std::string name = args.get_string("name");
        if (name.empty()) {
            out.code = "no_name";
            out.message = "Give the workflow a short name.";
            return out;
        }
        json::Value entry = json::Value::Object();
        entry.set("name", name);
        entry.set("description", args.get_string("description"));
        entry.set("steps", args.get_string("steps"));
        entry.set("created", Today());
        bool replaced = false;
        for (json::Value& item : items) {
            if (item.get_string("name") != name) continue;
            item = entry;
            replaced = true;
            break;
        }
        if (!replaced) items.push_back(entry);
        if (!SaveItems(path, items)) {
            out.code = "store_write_failed";
            out.message = "The workflow file could not be written.";
            return out;
        }
        out.data = json::Value::Object();
        out.data.set("replaced", replaced);
        out.data.set("count", static_cast<int64_t>(items.size()));
        out.ok = true;
        return out;
    }
    if (action == "delete") {
        const std::string name = args.get_string("name");
        if (name.empty()) {
            out.code = "no_name";
            out.message = "Give the workflow name to delete.";
            return out;
        }
        size_t removed = 0;
        items.erase(std::remove_if(items.begin(), items.end(), [&](const json::Value& item) {
            const bool match = item.get_string("name") == name;
            if (match) ++removed;
            return match;
        }), items.end());
        if (!removed) {
            out.code = "not_found";
            out.message = "No workflow has that name.";
            return out;
        }
        if (!SaveItems(path, items)) {
            out.code = "store_write_failed";
            out.message = "The workflow file could not be written.";
            return out;
        }
        out.data = json::Value::Object();
        out.data.set("removed", static_cast<int64_t>(removed));
        out.ok = true;
        return out;
    }
    out.code = "bad_action";
    out.message = "Unknown action; use list, save or delete.";
    return out;
}

}  // namespace

ToolOutcome RunMemoryTool(const std::string& name, const json::Value& args) {
    if (name == "manage_memory") return RunMemory(args);
    if (name == "manage_workflows") return RunWorkflows(args);
    ToolOutcome out;
    out.code = "unknown_tool";
    out.message = "This version does not have that tool.";
    return out;
}

}  // namespace luling::app::ai
