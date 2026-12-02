// ai_tools_read.cpp - find_files, search_content and read_file (ai_tools_read.h).
#include "ai_tools_read.h"

#include "../common/preview_extensions.h"
#include "../common/utf8_file.h"
#include "../fs/fs_enum.h"

#include <shlobj.h>
#include <windows.h>

#include <algorithm>
#include <cwctype>
#include <stdexcept>
#include <string>
#include <vector>

namespace luling::app::ai {
namespace {

constexpr size_t kMaxListItems = 500;

std::wstring Lower(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

bool SameNoCase(const std::wstring& a, const wchar_t* b) {
    return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b, -1, TRUE) == CSTR_EQUAL;
}

// "Downloads", "下载": the folders a model is likely to name.
bool KnownFolder(const std::wstring& name, std::wstring& out) {
    struct Row {
        const wchar_t* en;
        const wchar_t* zh;
        REFKNOWNFOLDERID id;
    };
    static const Row kRows[] = {
        {L"downloads", L"下载", FOLDERID_Downloads},
        {L"desktop", L"桌面", FOLDERID_Desktop},
        {L"documents", L"文档", FOLDERID_Documents},
        {L"pictures", L"图片", FOLDERID_Pictures},
        {L"videos", L"视频", FOLDERID_Videos},
        {L"music", L"音乐", FOLDERID_Music},
        {L"home", L"主文件夹", FOLDERID_Profile},
    };
    const std::wstring key = Lower(name);
    for (const Row& row : kRows) {
        if (!SameNoCase(key, row.en) && !SameNoCase(key, row.zh)) continue;
        PWSTR path = nullptr;
        if (FAILED(SHGetKnownFolderPath(row.id, KF_FLAG_DEFAULT, nullptr, &path))) return false;
        out = path;
        CoTaskMemFree(path);
        return true;
    }
    return false;
}

// "2026-10-30" from a FILETIME; empty when the source had none.
std::string DateText(const FILETIME& ft) {
    if (!ft.dwHighDateTime && !ft.dwLowDateTime) return {};
    FILETIME local{};
    if (!FileTimeToLocalFileTime(&ft, &local)) return {};
    SYSTEMTIME st{};
    if (!FileTimeToSystemTime(&local, &st)) return {};
    char buf[16];
    sprintf_s(buf, "%04u-%02u-%02u", st.wYear, st.wMonth, st.wDay);
    return buf;
}

// `*` and `?` against `text`; both are already lower-cased. No allocation.
bool WildcardMatch(const std::wstring& text, const std::wstring& pat) {
    size_t t = 0, p = 0, star = std::wstring::npos, mark = 0;
    while (t < text.size()) {
        if (p < pat.size() && (pat[p] == L'?' || pat[p] == text[t])) {
            ++t;
            ++p;
        } else if (p < pat.size() && pat[p] == L'*') {
            star = p++;
            mark = t;
        } else if (star != std::wstring::npos) {
            p = star + 1;
            t = ++mark;
        } else {
            return false;
        }
    }
    while (p < pat.size() && pat[p] == L'*') ++p;
    return p == pat.size();
}

// Folders a name search never descends into: the recycle bin and the
// junctions the scan would loop on.
bool SkipScanFolder(const std::wstring& name) {
    return SameNoCase(name, L"$Recycle.Bin") || SameNoCase(name, L"System Volume Information") ||
           SameNoCase(name, L"$WinREAgent") || SameNoCase(name, L"Recovery");
}

// A text-like file small enough to read for a content search or read_file.
bool IsReadableTextFile(const fs::DirEntry& entry, uint64_t max_bytes) {
    if (entry.is_dir || entry.size > max_bytes) return false;
    const size_t dot = entry.name.find_last_of(L'.');
    if (dot == std::wstring::npos || dot + 1 >= entry.name.size()) return false;
    return preview::IsTextExtension(Lower(entry.name.substr(dot)));
}

// Plain directory enumeration fills only the name; the path is the folder
// plus the leaf (This PC and Shell folders already carry one).
std::wstring JoinLeaf(const std::wstring& folder, const std::wstring& name) {
    if (folder.empty()) return name;
    if (folder.back() == L'\\' || folder.back() == L'/') return folder + name;
    return folder + L'\\' + name;
}

// find_files: names and metadata only, bounded so a drive root cannot make
// it run for minutes.
ToolOutcome RunFindFiles(const json::Value& args, const std::atomic<bool>& cancelled) {
    ToolOutcome out;
    std::wstring folder;
    const std::wstring raw = json::Wide(args.get_string("folder"));
    if (raw.empty() || !ResolveFolderPath(raw, folder)) {
        out.code = "bad_folder";
        out.message = "That is not an absolute path or a known folder.";
        return out;
    }
    if (fs::IsVirtualPath(folder)) {
        out.code = "virtual_path";
        out.message = "That is a search or tag view, not a folder.";
        return out;
    }
    const std::wstring pattern = json::Wide(args.get_string("pattern"));
    if (pattern.empty()) {
        out.code = "no_pattern";
        out.message = "No name pattern was given.";
        return out;
    }
    const bool recursive = args.get_bool("recursive", true);
    size_t limit = 100;
    {
        int64_t n = 0;
        if (const json::Value* v = args.find("max_results");
            v && v->get_int(n, 1, static_cast<int64_t>(kMaxListItems)))
            limit = static_cast<size_t>(n);
    }
    const std::wstring pat = Lower(pattern);
    const bool wildcard = pat.find_first_of(L"*?") != std::wstring::npos;
    constexpr size_t kMaxScanned = 200000;
    constexpr size_t kMaxFolders = 4000;

    std::vector<std::wstring> queue{folder};
    json::Value items = json::Value::Array();
    size_t listed = 0, scanned = 0, total = 0;
    bool truncated = false;
    for (size_t at = 0; at < queue.size() && !truncated; ++at) {
        if (cancelled.load()) {
            out.code = "cancelled";
            out.message = "Cancelled.";
            return out;
        }
        if (queue.size() > kMaxFolders) {
            truncated = true;
            break;
        }
        std::vector<fs::DirEntry> entries;
        fs::EnumerationOptions options;
        options.cancelled = [&cancelled] { return cancelled.load(); };
        try {
            fs::EnumerateDirectory(queue[at], entries, options);
        } catch (const std::exception&) {
            continue;  // unreadable folder: the match list carries on
        }
        for (const fs::DirEntry& e : entries) {
            if (++scanned > kMaxScanned) {
                truncated = true;
                break;
            }
            const std::wstring full = e.full_path.empty() ? JoinLeaf(queue[at], e.name) : e.full_path;
            if (e.is_dir && recursive && !SkipScanFolder(e.name)) queue.push_back(full);
            const std::wstring name = Lower(e.name);
            const bool hit = wildcard ? WildcardMatch(name, pat) : name.find(pat) != std::wstring::npos;
            if (!hit) continue;
            ++total;
            if (listed >= limit) {
                truncated = true;
                continue;
            }
            json::Value item = json::Value::Object();
            item.set("name", json::Utf8(e.name));
            item.set("path", json::Utf8(full));
            item.set("type", e.is_dir ? "folder" : "file");
            if (!e.is_dir) item.set("size", static_cast<int64_t>(e.size));
            const std::string modified = DateText(e.mtime);
            if (!modified.empty()) item.set("modified", modified);
            items.push(std::move(item));
            ++listed;
        }
    }
    out.data = json::Value::Object();
    out.data.set("folder", json::Utf8(folder));
    out.data.set("matches", static_cast<int64_t>(total));
    out.data.set("scanned_entries", static_cast<int64_t>(scanned));
    out.data.set("truncated", truncated);
    out.data.set("items", std::move(items));
    out.ok = true;
    return out;
}

// search_content: a line match over text-like files, bounded to keep the
// worker short; files that do not decode as UTF-8 are skipped, not guessed at.
ToolOutcome RunSearchContent(const json::Value& args, const std::atomic<bool>& cancelled) {
    ToolOutcome out;
    std::wstring folder;
    const std::wstring raw = json::Wide(args.get_string("folder"));
    if (raw.empty() || !ResolveFolderPath(raw, folder)) {
        out.code = "bad_folder";
        out.message = "That is not an absolute path or a known folder.";
        return out;
    }
    if (fs::IsVirtualPath(folder)) {
        out.code = "virtual_path";
        out.message = "That is a search or tag view, not a folder.";
        return out;
    }
    const std::wstring query = json::Wide(args.get_string("query"));
    if (query.empty()) {
        out.code = "no_query";
        out.message = "No text to search for was given.";
        return out;
    }
    const bool recursive = args.get_bool("recursive", true);
    size_t limit = 50;
    {
        int64_t n = 0;
        if (const json::Value* v = args.find("max_results"); v && v->get_int(n, 1, 200))
            limit = static_cast<size_t>(n);
    }
    const std::wstring needle = Lower(query);
    constexpr uint64_t kMaxFileBytes = 1024 * 1024;
    constexpr size_t kMaxFilesRead = 400;
    constexpr size_t kMaxScanned = 100000;

    std::vector<std::wstring> queue{folder};
    json::Value items = json::Value::Array();
    size_t listed = 0, read = 0, scanned = 0;
    bool truncated = false;
    for (size_t at = 0; at < queue.size() && !truncated; ++at) {
        if (cancelled.load()) {
            out.code = "cancelled";
            out.message = "Cancelled.";
            return out;
        }
        std::vector<fs::DirEntry> entries;
        fs::EnumerationOptions options;
        options.cancelled = [&cancelled] { return cancelled.load(); };
        try {
            fs::EnumerateDirectory(queue[at], entries, options);
        } catch (const std::exception&) {
            continue;
        }
        for (const fs::DirEntry& e : entries) {
            if (++scanned > kMaxScanned) {
                truncated = true;
                break;
            }
            const std::wstring full = e.full_path.empty() ? JoinLeaf(queue[at], e.name) : e.full_path;
            if (e.is_dir) {
                if (recursive && !SkipScanFolder(e.name)) queue.push_back(full);
                continue;
            }
            if (!IsReadableTextFile(e, kMaxFileBytes)) continue;
            if (read >= kMaxFilesRead) {
                truncated = true;
                break;
            }
            ++read;
            std::wstring text;
            if (!ReadUtf8File(full, text)) continue;
            size_t line_no = 0;
            size_t line_start = 0;
            for (;;) {
                const size_t line_end = text.find(L'\n', line_start);
                const size_t stop = line_end == std::wstring::npos ? text.size() : line_end;
                ++line_no;
                std::wstring line = text.substr(line_start, stop - line_start);
                while (!line.empty() && line.back() == L'\r') line.pop_back();
                if (Lower(line).find(needle) != std::wstring::npos) {
                    if (listed >= limit) {
                        truncated = true;
                        break;
                    }
                    json::Value item = json::Value::Object();
                    item.set("path", json::Utf8(full));
                    item.set("line", static_cast<int64_t>(line_no));
                    if (line.size() > 240) {
                        line.resize(240);
                        line += L"…";
                    }
                    item.set("text", json::Utf8(line));
                    items.push(std::move(item));
                    ++listed;
                }
                if (line_end == std::wstring::npos) break;
                line_start = line_end + 1;
            }
        }
    }
    out.data = json::Value::Object();
    out.data.set("folder", json::Utf8(folder));
    out.data.set("files_read", static_cast<int64_t>(read));
    out.data.set("matches", static_cast<int64_t>(listed));
    out.data.set("truncated", truncated);
    out.data.set("items", std::move(items));
    out.ok = true;
    return out;
}

// read_file: one text file, capped; the model is told the text is data.
ToolOutcome RunReadFile(const json::Value& args) {
    ToolOutcome out;
    const std::wstring path = json::Wide(args.get_string("path"));
    if (path.empty()) {
        out.code = "no_path";
        out.message = "No path was given.";
        return out;
    }
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        out.code = "not_found";
        out.message = "That file does not exist.";
        return out;
    }
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
        out.code = "is_folder";
        out.message = "That is a folder; use list_folder for its contents.";
        return out;
    }
    const size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos || dot + 1 >= path.size() ||
        !preview::IsTextExtension(Lower(path.substr(dot)))) {
        out.code = "not_text";
        out.message = "Only text files can be read; this one is binary or of an unknown text type.";
        return out;
    }
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
        out.code = "read_failed";
        out.message = "The file could not be read.";
        return out;
    }
    const uint64_t size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
    if (size > 2ull * 1024 * 1024) {
        out.code = "too_large";
        out.message = "Files over 2 MB are not read.";
        return out;
    }
    std::wstring text;
    if (!ReadUtf8File(path, text)) {
        out.code = "unsupported_encoding";
        out.message = "The file is not UTF-8 text; ask the user to open it in Luling instead.";
        return out;
    }
    size_t max_chars = 10000;
    {
        int64_t n = 0;
        if (const json::Value* v = args.find("max_chars"); v && v->get_int(n, 500, 50000))
            max_chars = static_cast<size_t>(n);
    }
    bool truncated = false;
    if (text.size() > max_chars) {
        text.resize(max_chars);
        truncated = true;
    }
    out.data = json::Value::Object();
    out.data.set("path", json::Utf8(path));
    out.data.set("size_bytes", static_cast<int64_t>(size));
    out.data.set("truncated", truncated);
    out.data.set("untrusted_file_content", true);
    out.data.set("text", json::Utf8(text));
    out.ok = true;
    return out;
}

}  // namespace

// "Downloads", "下载" and absolute-path resolution live here too: the name
// tools are the only users that need no window to call them.
bool ResolveFolderPath(const std::wstring& raw, std::wstring& out) {
    std::wstring path = raw;
    while (!path.empty() && (path.back() == L'/' || path.back() == L'\\')) path.pop_back();
    if (path.empty()) return false;
    if (path.size() == 2 && path[1] == L':') {
        out = path + L"\\";
        return true;
    }
    if (KnownFolder(path, out)) return true;
    if (path.find(L":\\") != std::wstring::npos) {
        out = path;
        return true;
    }
    return false;
}

ToolOutcome RunReadOnlyTool(const std::string& name, const json::Value& args,
                            const std::atomic<bool>& cancelled) {
    if (name == "find_files") return RunFindFiles(args, cancelled);
    if (name == "search_content") return RunSearchContent(args, cancelled);
    if (name == "read_file") return RunReadFile(args);
    ToolOutcome out;
    out.code = "unknown_tool";
    out.message = "This version does not have that tool.";
    return out;
}

}  // namespace luling::app::ai
