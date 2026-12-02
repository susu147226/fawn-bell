// ai_tools_extra.cpp - Properties, folder compare, archive listing, disk
// usage, duplicate discovery and the web tools (ai_tools_extra.h). Worker
// thread only; no AppState.
#include "ai_tools_extra.h"

#include "ai_web_search.h"

#include "../common/json_value.h"
#include "../common/preview_extensions.h"
#include "../common/utf8_file.h"
#include "../fs/fs_enum.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace luling::app::ai {
namespace {

std::wstring Lower(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

bool SameNoCase(const std::wstring& a, const wchar_t* b) {
    return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b, -1, TRUE) == CSTR_EQUAL;
}

std::wstring JoinLeaf(const std::wstring& folder, const std::wstring& name) {
    if (folder.empty()) return name;
    if (folder.back() == L'\\' || folder.back() == L'/') return folder + name;
    return folder + L'\\' + name;
}

bool SkipScanFolder(const std::wstring& name) {
    return SameNoCase(name, L"$Recycle.Bin") || SameNoCase(name, L"System Volume Information") ||
           SameNoCase(name, L"$WinREAgent") || SameNoCase(name, L"Recovery");
}

std::string DateText(const FILETIME& ft) {
    if (!ft.dwHighDateTime && !ft.dwLowDateTime) return {};
    FILETIME local{};
    if (!FileTimeToLocalFileTime(&ft, &local)) return {};
    SYSTEMTIME st{};
    if (!FileTimeToSystemTime(&local, &st)) return {};
    char buf[24];
    sprintf_s(buf, "%04u-%02u-%02u %02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    return buf;
}

uint64_t FileTimeValue(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

// get_properties: up to 50 items, metadata only.
ToolOutcome RunGetProperties(const json::Value& args) {
    ToolOutcome out;
    const json::Value* paths = args.find("paths");
    if (!paths || !paths->is_array() || paths->size() == 0) {
        out.code = "no_paths";
        out.message = "No paths were given.";
        return out;
    }
    if (paths->size() > 50) {
        out.code = "too_many";
        out.message = "At most 50 paths per call.";
        return out;
    }
    json::Value items = json::Value::Array();
    size_t failed = 0;
    for (const auto& raw : paths->items()) {
        const std::wstring path = json::Wide(raw.as_string());
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (path.empty() || !GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
            ++failed;
            continue;
        }
        json::Value item = json::Value::Object();
        const size_t slash = path.find_last_of(L"\\/");
        item.set("name", json::Utf8(slash == std::wstring::npos ? path : path.substr(slash + 1)));
        item.set("path", json::Utf8(path));
        const bool is_dir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        item.set("type", is_dir ? "folder" : "file");
        item.set("size", static_cast<int64_t>((static_cast<uint64_t>(data.nFileSizeHigh) << 32) |
                                              data.nFileSizeLow));
        item.set("created", DateText(data.ftCreationTime));
        item.set("modified", DateText(data.ftLastWriteTime));
        item.set("accessed", DateText(data.ftLastAccessTime));
        json::Value attrs = json::Value::Array();
        if (data.dwFileAttributes & FILE_ATTRIBUTE_READONLY) attrs.push("read_only");
        if (data.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) attrs.push("hidden");
        if (data.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) attrs.push("system");
        if (data.dwFileAttributes & FILE_ATTRIBUTE_ARCHIVE) attrs.push("archive");
        if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) attrs.push("link");
        item.set("attributes", std::move(attrs));
        if (is_dir) {
            // A folder's own size is meaningless; its top-level counts are not.
            std::vector<fs::DirEntry> entries;
            try {
                fs::EnumerateDirectory(path, entries);
            } catch (const std::exception&) {
            }
            size_t folders = 0, files = 0;
            for (const fs::DirEntry& e : entries)
                (e.is_dir ? folders : files)++;
            item.set("folders", static_cast<int64_t>(folders));
            item.set("files", static_cast<int64_t>(files));
        }
        items.push(std::move(item));
    }
    out.data = json::Value::Object();
    out.data.set("count", static_cast<int64_t>(items.size()));
    out.data.set("missing", static_cast<int64_t>(failed));
    out.data.set("items", std::move(items));
    out.ok = true;
    return out;
}

// compare_folders: top level only, names case-insensitive, a modified time
// difference of two seconds or less counts as the same.
ToolOutcome RunCompareFolders(const json::Value& args) {
    ToolOutcome out;
    std::wstring left = json::Wide(args.get_string("left"));
    std::wstring right = json::Wide(args.get_string("right"));
    if (left.empty() || right.empty() || !ResolveFolderPath(left, left) || !ResolveFolderPath(right, right)) {
        out.code = "bad_folder";
        out.message = "Give two folders: absolute paths or known folder names.";
        return out;
    }
    auto load = [](const std::wstring& folder, std::map<std::wstring, fs::DirEntry>& out_map,
                   ToolOutcome& fail) -> bool {
        std::vector<fs::DirEntry> entries;
        try {
            fs::EnumerationOptions options;
            fs::EnumerateDirectory(folder, entries, options);
        } catch (const std::exception& e) {
            fail.code = "read_failed";
            fail.message = e.what();
            return false;
        }
        for (fs::DirEntry& e : entries) out_map.emplace(Lower(e.name), std::move(e));
        return true;
    };
    std::map<std::wstring, fs::DirEntry> left_map, right_map;
    if (!load(left, left_map, out) || !load(right, right_map, out)) return out;

    constexpr uint64_t kTolerance = 2ull * 10000000ull;  // 2 s in FILETIME ticks
    json::Value only_left = json::Value::Array(), only_right = json::Value::Array();
    json::Value newer_left = json::Value::Array(), newer_right = json::Value::Array();
    json::Value size_diff = json::Value::Array();
    size_t identical = 0;
    constexpr size_t kMaxList = 50;
    for (const auto& [key, e] : left_map) {
        const auto it = right_map.find(key);
        if (it == right_map.end()) {
            if (only_left.size() < kMaxList) only_left.push(json::Utf8(e.name));
            continue;
        }
        const fs::DirEntry& o = it->second;
        if (e.is_dir != o.is_dir) {
            if (size_diff.size() < kMaxList) size_diff.push(json::Utf8(e.name));
            continue;
        }
        if (!e.is_dir && e.size != o.size) {
            if (size_diff.size() < kMaxList) size_diff.push(json::Utf8(e.name));
            continue;
        }
        const uint64_t a = FileTimeValue(e.mtime), b = FileTimeValue(o.mtime);
        if (a > b && a - b > kTolerance) {
            if (newer_left.size() < kMaxList) newer_left.push(json::Utf8(e.name));
        } else if (b > a && b - a > kTolerance) {
            if (newer_right.size() < kMaxList) newer_right.push(json::Utf8(e.name));
        } else {
            ++identical;
        }
    }
    for (const auto& [key, e] : right_map)
        if (!left_map.count(key) && only_right.size() < kMaxList) only_right.push(json::Utf8(e.name));

    const bool any_truncated = only_left.size() >= kMaxList || only_right.size() >= kMaxList ||
                               newer_left.size() >= kMaxList || newer_right.size() >= kMaxList ||
                               size_diff.size() >= kMaxList;
    out.data = json::Value::Object();
    out.data.set("left", json::Utf8(left));
    out.data.set("right", json::Utf8(right));
    out.data.set("only_left", std::move(only_left));
    out.data.set("only_right", std::move(only_right));
    out.data.set("newer_left", std::move(newer_left));
    out.data.set("newer_right", std::move(newer_right));
    out.data.set("different_size", std::move(size_diff));
    out.data.set("identical", static_cast<int64_t>(identical));
    out.data.set("truncated", any_truncated);
    out.ok = true;
    return out;
}

// inspect_archive: ZIP central directory only; other formats go through the
// preview host and have no synchronous listing here.
ToolOutcome RunInspectArchive(const json::Value& args) {
    ToolOutcome out;
    const std::wstring path = json::Wide(args.get_string("path"));
    if (path.empty()) {
        out.code = "no_path";
        out.message = "No archive path was given.";
        return out;
    }
    const size_t dot = path.find_last_of(L'.');
    const std::wstring ext = dot == std::wstring::npos ? std::wstring() : Lower(path.substr(dot));
    if (ext != L".zip") {
        out.code = "unsupported_archive";
        out.message = "Only .zip archives can be listed here; open other formats in Luling's preview.";
        return out;
    }
    size_t limit = 150;
    {
        int64_t n = 0;
        if (const json::Value* v = args.find("max_entries"); v && v->get_int(n, 10, 500))
            limit = static_cast<size_t>(n);
    }
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        out.code = "not_found";
        out.message = "That archive does not exist.";
        return out;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 22) {
        CloseHandle(file);
        out.code = "not_zip";
        out.message = "The file is too small to be a zip archive.";
        return out;
    }
    // End of central directory: scan the last 64 KB for the signature.
    const uint64_t tail_len = (std::min)(static_cast<uint64_t>(size.QuadPart), 65536ull);
    std::vector<uint8_t> tail(static_cast<size_t>(tail_len));
    LARGE_INTEGER at{};
    at.QuadPart = size.QuadPart - static_cast<LONGLONG>(tail_len);
    if (!SetFilePointerEx(file, at, nullptr, FILE_BEGIN) ||
        !ReadFile(file, tail.data(), static_cast<DWORD>(tail.size()), nullptr, nullptr)) {
        CloseHandle(file);
        out.code = "read_failed";
        out.message = "The archive could not be read.";
        return out;
    }
    const auto u16 = [](const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); };
    const auto u32 = [](const uint8_t* p) {
        return static_cast<uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
    };
    size_t eocd = tail.size();
    for (size_t i = tail.size() - 22 + 1; i-- > 0;) {
        if (tail[i] == 0x50 && tail[i + 1] == 0x4b && tail[i + 2] == 0x05 && tail[i + 3] == 0x06) {
            eocd = i;
            break;
        }
    }
    if (eocd == tail.size()) {
        CloseHandle(file);
        out.code = "not_zip";
        out.message = "No zip directory was found; the file may be another archive format.";
        return out;
    }
    const uint16_t total_entries = u16(&tail[eocd + 10]);
    const uint32_t cd_offset = u32(&tail[eocd + 16]);
    if (total_entries == 0xFFFF || cd_offset == 0xFFFFFFFF) {
        CloseHandle(file);
        out.code = "zip64";
        out.message = "Zip64 archives are not listed here; open it in Luling's preview.";
        return out;
    }
    // Walk the central directory from its offset.
    std::vector<uint8_t> cd;
    {
        LARGE_INTEGER cd_at{};
        cd_at.QuadPart = cd_offset;
        const uint64_t read_len = (std::min)(static_cast<uint64_t>(size.QuadPart) - cd_offset,
                                             4ull * 1024 * 1024);
        cd.resize(static_cast<size_t>(read_len));
        if (!SetFilePointerEx(file, cd_at, nullptr, FILE_BEGIN) ||
            !ReadFile(file, cd.data(), static_cast<DWORD>(cd.size()), nullptr, nullptr)) {
            CloseHandle(file);
            out.code = "read_failed";
            out.message = "The archive directory could not be read.";
            return out;
        }
    }
    CloseHandle(file);
    json::Value items = json::Value::Array();
    uint64_t total_uncompressed = 0;
    size_t listed = 0;
    size_t at2 = 0;
    while (at2 + 46 <= cd.size() && listed < limit) {
        if (!(cd[at2] == 0x50 && cd[at2 + 1] == 0x4b && cd[at2 + 2] == 0x01 && cd[at2 + 3] == 0x02)) break;
        const uint16_t flags = u16(&cd[at2 + 8]);
        const uint32_t compressed = u32(&cd[at2 + 20]);
        const uint32_t uncompressed = u32(&cd[at2 + 24]);
        const uint16_t name_len = u16(&cd[at2 + 28]);
        const uint16_t extra_len = u16(&cd[at2 + 30]);
        const uint16_t comment_len = u16(&cd[at2 + 32]);
        if (at2 + 46 + name_len > cd.size()) break;
        std::string name(reinterpret_cast<const char*>(&cd[at2 + 46]), name_len);
        if (flags & 0x800) {
            // UTF-8 flagged: keep as is.
        } else {
            // CP437/ANSI names: best-effort conversion for display.
            wchar_t wide[512]{};
            const int n = MultiByteToWideChar(CP_ACP, 0, name.c_str(), static_cast<int>(name.size()),
                                              wide, 512);
            if (n > 0) name = json::Utf8(std::wstring(wide, static_cast<size_t>(n)));
        }
        json::Value item = json::Value::Object();
        const bool is_dir = !name.empty() && name.back() == '/';
        item.set("path", name);
        item.set("type", is_dir ? "folder" : "file");
        if (!is_dir) {
            item.set("size", static_cast<int64_t>(uncompressed));
            item.set("compressed_size", static_cast<int64_t>(compressed));
            total_uncompressed += uncompressed;
        }
        items.push(std::move(item));
        ++listed;
        at2 += 46u + name_len + extra_len + comment_len;
    }
    out.data = json::Value::Object();
    out.data.set("path", json::Utf8(path));
    out.data.set("entries", static_cast<int64_t>(total_entries));
    out.data.set("listed", static_cast<int64_t>(listed));
    out.data.set("truncated", listed < total_entries);
    out.data.set("uncompressed_bytes", static_cast<int64_t>(total_uncompressed));
    out.data.set("items", std::move(items));
    out.ok = true;
    return out;
}

// disk_usage: capacity and free space from Win32, the Recycle Bin size from
// the shell; no walk of the drive.
ToolOutcome RunDiskUsage(const json::Value& args) {
    ToolOutcome out;
    std::string drive = args.get_string("drive");
    if (drive.empty()) drive = "C";
    wchar_t letter = static_cast<wchar_t>(std::towupper(
        static_cast<wchar_t>(static_cast<unsigned char>(drive[0]))));
    if (letter < L'A' || letter > L'Z') {
        out.code = "bad_drive";
        out.message = "Give a drive letter such as C.";
        return out;
    }
    const std::wstring root = std::wstring(1, letter) + L":\\";
    ULARGE_INTEGER free_for_user{}, total{}, free_total{};
    if (!GetDiskFreeSpaceExW(root.c_str(), &free_for_user, &total, &free_total)) {
        out.code = "no_drive";
        out.message = "That drive is not available.";
        return out;
    }
    uint64_t bin_bytes = 0, bin_items = 0;
    SHQUERYRBINFO bin{sizeof(bin)};
    if (SUCCEEDED(SHQueryRecycleBinW(root.c_str(), &bin))) {
        bin_bytes = static_cast<uint64_t>(bin.i64Size);
        bin_items = static_cast<uint64_t>(bin.i64NumItems);
    }
    out.data = json::Value::Object();
    out.data.set("drive", json::Utf8(root));
    out.data.set("total_bytes", static_cast<int64_t>(total.QuadPart));
    out.data.set("free_bytes", static_cast<int64_t>(free_total.QuadPart));
    out.data.set("used_bytes", static_cast<int64_t>(total.QuadPart - free_total.QuadPart));
    out.data.set("recycle_bin_bytes", static_cast<int64_t>(bin_bytes));
    out.data.set("recycle_bin_items", static_cast<int64_t>(bin_items));
    out.ok = true;
    return out;
}

// find_duplicates: same size first, then the first 64 KB, then byte by byte.
// Read-only: the result says what to keep; nothing is deleted here.
ToolOutcome RunFindDuplicates(const json::Value& args, const std::atomic<bool>& cancelled) {
    ToolOutcome out;
    std::vector<std::wstring> roots;
    if (const json::Value* folders = args.find("folders"); folders && folders->is_array()) {
        for (const auto& raw : folders->items()) {
            std::wstring folder;
            if (ResolveFolderPath(json::Wide(raw.as_string()), folder)) roots.push_back(std::move(folder));
        }
    }
    if (roots.empty()) {
        out.code = "no_folders";
        out.message = "Give the folders to search in.";
        return out;
    }
    const bool prefer_newest = args.get_string("prefer") == "newest";
    constexpr size_t kMaxScanned = 200000;
    constexpr size_t kMaxGroups = 100;
    constexpr uint64_t kMinBytes = 1024;

    std::map<uint64_t, std::vector<fs::DirEntry>> by_size;
    std::vector<std::wstring> queue = roots;
    size_t scanned = 0;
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
            if (e.is_dir) {
                if (!SkipScanFolder(e.name)) queue.push_back(JoinLeaf(queue[at], e.name));
                continue;
            }
            if (e.size < kMinBytes) continue;
            fs::DirEntry copy = e;
            copy.full_path = e.full_path.empty() ? JoinLeaf(queue[at], e.name) : e.full_path;
            by_size[e.size].push_back(std::move(copy));
        }
    }

    auto same_head = [](const std::wstring& a, const std::wstring& b, uint64_t size) {
        HANDLE fa = CreateFileW(a.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        HANDLE fb = CreateFileW(b.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        bool same = fa != INVALID_HANDLE_VALUE && fb != INVALID_HANDLE_VALUE;
        const size_t chunk = static_cast<size_t>((std::min<uint64_t>)(size, 65536ull));
        std::vector<uint8_t> ab(chunk), bb(chunk);
        DWORD ra = 0, rb = 0;
        if (same)
            same = ReadFile(fa, ab.data(), static_cast<DWORD>(chunk), &ra, nullptr) && ra == chunk;
        if (same)
            same = ReadFile(fb, bb.data(), static_cast<DWORD>(chunk), &rb, nullptr) && rb == chunk;
        if (same) same = ab == bb;
        if (fa != INVALID_HANDLE_VALUE) CloseHandle(fa);
        if (fb != INVALID_HANDLE_VALUE) CloseHandle(fb);
        return same;
    };
    auto same_all = [](const std::wstring& a, const std::wstring& b) {
        HANDLE fa = CreateFileW(a.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        HANDLE fb = CreateFileW(b.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        bool same = fa != INVALID_HANDLE_VALUE && fb != INVALID_HANDLE_VALUE;
        std::vector<uint8_t> ab(256 * 1024), bb(256 * 1024);
        while (same) {
            DWORD ra = 0, rb = 0;
            const bool oka = ReadFile(fa, ab.data(), static_cast<DWORD>(ab.size()), &ra, nullptr) != FALSE;
            const bool okb = ReadFile(fb, bb.data(), static_cast<DWORD>(bb.size()), &rb, nullptr) != FALSE;
            if (!oka || !okb || ra != rb) {
                same = false;
                break;
            }
            if (ra == 0) break;
            if (std::memcmp(ab.data(), bb.data(), ra) != 0) {
                same = false;
                break;
            }
        }
        if (fa != INVALID_HANDLE_VALUE) CloseHandle(fa);
        if (fb != INVALID_HANDLE_VALUE) CloseHandle(fb);
        return same;
    };

    json::Value groups = json::Value::Array();
    size_t extra_copies = 0;
    uint64_t extra_bytes = 0;
    for (auto& [size, files] : by_size) {
        if (files.size() < 2) continue;
        if (cancelled.load()) {
            out.code = "cancelled";
            out.message = "Cancelled.";
            return out;
        }
        // Group the same-content ones: each file joins the first representative
        // it matches (head, then whole file).
        std::vector<std::vector<const fs::DirEntry*>> content_groups;
        for (const fs::DirEntry& candidate : files) {
            bool joined = false;
            for (auto& group : content_groups) {
                const fs::DirEntry& rep = *group.front();
                if (!same_head(rep.full_path, candidate.full_path, size)) continue;
                if (size > 65536 && !same_all(rep.full_path, candidate.full_path)) continue;
                group.push_back(&candidate);
                joined = true;
                break;
            }
            if (!joined) content_groups.push_back({&candidate});
        }
        for (const auto& group : content_groups) {
            if (group.size() < 2) continue;
            if (groups.size() >= kMaxGroups) {
                truncated = true;
                break;
            }
            // Keep the earliest or newest; ties keep the first listed.
            size_t keep = 0;
            for (size_t i = 1; i < group.size(); ++i) {
                const uint64_t a = FileTimeValue(group[i]->mtime), b = FileTimeValue(group[keep]->mtime);
                if (prefer_newest ? a > b : a < b) keep = i;
            }
            json::Value entry = json::Value::Object();
            entry.set("size", static_cast<int64_t>(size));
            entry.set("keep", json::Utf8(group[keep]->full_path));
            json::Value copied = json::Value::Array();
            for (const auto& e : group) copied.push(json::Utf8(e->full_path));
            entry.set("files", std::move(copied));
            groups.push(std::move(entry));
            extra_copies += group.size() - 1;
            extra_bytes += size * (group.size() - 1);
        }
    }
    const int64_t groups_count = static_cast<int64_t>(groups.size());
    out.data = json::Value::Object();
    out.data.set("groups", std::move(groups));
    out.data.set("groups_count", groups_count);
    out.data.set("extra_copies", static_cast<int64_t>(extra_copies));
    out.data.set("extra_bytes", static_cast<int64_t>(extra_bytes));
    out.data.set("scanned_files", static_cast<int64_t>(scanned));
    out.data.set("truncated", truncated);
    out.data.set("note", "Read-only result; delete extra copies in Luling's 重复文件 page.");
    out.ok = true;
    return out;
}

ToolOutcome RunWebSearch(const json::Value& args, const std::atomic<bool>& cancelled) {
    ToolOutcome out;
    const std::string query = args.get_string("query");
    if (query.empty()) {
        out.code = "no_query";
        out.message = "No search query was given.";
        return out;
    }
    int64_t max_results = 6;
    if (const json::Value* v = args.find("max_results"); v && v->get_int(max_results, 1, 10)) {
    } else {
        max_results = 6;
    }
    WebSearchConfig cfg;  // provider auto: DuckDuckGo HTML, then Bing HTML, no key
    const WebSearchResponse resp = WebSearch(query, static_cast<size_t>(max_results), std::move(cfg), cancelled);
    if (!resp.ok) {
        out.code = resp.error_code.empty() ? "search_failed" : resp.error_code;
        out.message = resp.error_message.empty() ? "Web search failed." : resp.error_message;
        return out;
    }
    out.data = json::Value::Object();
    out.data.set("engine", resp.engine);
    out.data.set("untrusted_web_content", true);
    json::Value list = json::Value::Array();
    for (const WebSearchItem& item : resp.results) {
        json::Value row = json::Value::Object();
        row.set("title", item.title);
        row.set("url", item.url);
        if (!item.source.empty()) row.set("source", item.source);
        if (!item.snippet.empty()) row.set("snippet", item.snippet);
        list.push(std::move(row));
    }
    out.data.set("count", static_cast<int64_t>(resp.results.size()));
    out.data.set("results", std::move(list));
    out.ok = true;
    return out;
}

ToolOutcome RunFetchUrl(const json::Value& args, const std::atomic<bool>& cancelled) {
    ToolOutcome out;
    const std::string url = args.get_string("url");
    if (url.empty()) {
        out.code = "no_url";
        out.message = "No URL was given.";
        return out;
    }
    int64_t max_chars = 10000;
    if (const json::Value* v = args.find("max_chars"); v && v->get_int(max_chars, 500, 24000)) {
    } else {
        max_chars = 10000;
    }
    const WebFetchResponse resp = FetchWebUrl(url, static_cast<size_t>(max_chars), cancelled);
    if (!resp.ok) {
        out.code = resp.error_code.empty() ? "fetch_failed" : resp.error_code;
        out.message = resp.error_message.empty() ? "Failed to read the webpage." : resp.error_message;
        return out;
    }
    size_t chars = 0;
    for (unsigned char c : resp.text)
        if ((c & 0xC0u) != 0x80u) ++chars;
    out.data = json::Value::Object();
    out.data.set("untrusted_web_content", true);
    out.data.set("url", resp.url);
    if (!resp.title.empty()) out.data.set("title", resp.title);
    if (!resp.content_type.empty()) out.data.set("content_type", resp.content_type);
    out.data.set("truncated", resp.truncated);
    out.data.set("chars", static_cast<int64_t>(chars));
    out.data.set("text", resp.text);
    out.ok = true;
    return out;
}

}  // namespace

ToolOutcome RunExtraTool(const std::string& name, const json::Value& args,
                         const std::atomic<bool>& cancelled) {
    if (name == "get_properties") return RunGetProperties(args);
    if (name == "compare_folders") return RunCompareFolders(args);
    if (name == "inspect_archive") return RunInspectArchive(args);
    if (name == "disk_usage") return RunDiskUsage(args);
    if (name == "find_duplicates") return RunFindDuplicates(args, cancelled);
    if (name == "web_search") return RunWebSearch(args, cancelled);
    if (name == "fetch_url") return RunFetchUrl(args, cancelled);
    ToolOutcome out;
    out.code = "unknown_tool";
    out.message = "This version does not have that tool.";
    return out;
}

}  // namespace luling::app::ai
