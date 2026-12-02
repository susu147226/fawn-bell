// ai_tools_task.cpp - run_task (ai_tools_task.h). The find conditions are
// applied on this PC over the file system (no index service), the plan is
// shown on one confirmation card, and the moves share one undo group; the
// optional zip is written store-method with a real CRC so any unzipper opens it.
#include "ai_tools_task.h"

#include "ai_broker.h"
#include "app_internal.h"
#include "app_navigation.h"
#include "../common/json_value.h"
#include "../common/preview_extensions.h"
#include "../fs/fs_enum.h"
#include "../ops/ops_manager.h"

#include <shlobj.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cwctype>
#include <map>
#include <string>
#include <vector>

namespace luling::app::ai {
namespace {

constexpr size_t kMaxTaskFiles = 2000;
constexpr size_t kMaxScanned = 200000;

std::wstring Lower(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

bool SameNoCase(const std::wstring& a, const wchar_t* b) {
    return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b, -1, TRUE) == CSTR_EQUAL;
}

bool SkipScanFolder(const std::wstring& name) {
    return SameNoCase(name, L"$Recycle.Bin") || SameNoCase(name, L"System Volume Information") ||
           SameNoCase(name, L"$WinREAgent") || SameNoCase(name, L"Recovery");
}

std::wstring Leaf(const std::wstring& path) {
    const size_t cut = path.find_last_of(L"\\/");
    return cut == std::wstring::npos ? path : path.substr(cut + 1);
}

std::wstring Join(const std::wstring& folder, const std::wstring& name) {
    if (folder.empty()) return name;
    if (folder.back() == L'\\' || folder.back() == L'/') return folder + name;
    return folder + L'\\' + name;
}

std::wstring KnownFolderPath(const KNOWNFOLDERID& id) {
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &p)) && p) out = p;
    CoTaskMemFree(p);
    return out;
}

// dest: an absolute path, a known folder, or "Documents\\发票" (known folder
// first, then subfolders).
std::wstring ResolveDest(std::wstring raw) {
    for (wchar_t& c : raw)
        if (c == L'/') c = L'\\';
    while (!raw.empty() && (raw.back() == L' ' || raw.back() == L'\t' || raw.back() == L'\\')) raw.pop_back();
    while (!raw.empty() && (raw.front() == L' ' || raw.front() == L'\t')) raw.erase(0, 1);
    if (raw.empty()) return {};
    if ((raw.size() >= 2 && raw[1] == L':') || raw.rfind(L"\\\\", 0) == 0) return raw;
    struct Known {
        const KNOWNFOLDERID* id;
        const wchar_t* names;
    };
    static const Known kKnown[] = {
        {&FOLDERID_Documents, L"documents|document|docs|文档|我的文档"},
        {&FOLDERID_Downloads, L"downloads|download|下载"},
        {&FOLDERID_Desktop, L"desktop|桌面"},
        {&FOLDERID_Pictures, L"pictures|picture|photos|图片|照片"},
        {&FOLDERID_Videos, L"videos|video|视频"},
        {&FOLDERID_Music, L"music|音乐"},
        {&FOLDERID_Profile, L"home|~|用户|个人文件夹"},
    };
    const size_t cut = raw.find(L'\\');
    const std::wstring head = Lower(raw.substr(0, cut));
    const std::wstring rest = cut == std::wstring::npos ? std::wstring() : raw.substr(cut + 1);
    for (const Known& known : kKnown) {
        bool hit = false;
        std::wstring_view names = known.names;
        while (!names.empty() && !hit) {
            const size_t bar = names.find(L'|');
            const std::wstring_view one = names.substr(0, bar);
            hit = one.size() == head.size() && _wcsnicmp(one.data(), head.c_str(), head.size()) == 0;
            names = bar == std::wstring_view::npos ? std::wstring_view() : names.substr(bar + 1);
        }
        if (!hit) continue;
        const std::wstring base = KnownFolderPath(*known.id);
        if (base.empty()) continue;
        return rest.empty() ? base : Join(base, rest);
    }
    return {};
}

// YYYY-MM / YYYY of the modified time, local.
std::wstring MonthOf(const FILETIME& ft) {
    FILETIME local{};
    SYSTEMTIME st{};
    if (!FileTimeToLocalFileTime(&ft, &local) || !FileTimeToSystemTime(&local, &st)) return {};
    wchar_t buf[16];
    swprintf_s(buf, L"%04u-%02u", st.wYear, st.wMonth);
    return buf;
}
std::wstring YearOf(const FILETIME& ft) {
    FILETIME local{};
    SYSTEMTIME st{};
    if (!FileTimeToLocalFileTime(&ft, &local) || !FileTimeToSystemTime(&local, &st)) return {};
    wchar_t buf[8];
    swprintf_s(buf, L"%04u", st.wYear);
    return buf;
}

// document / image / video / audio / archive / code / other, by extension.
const wchar_t* KindOf(const std::wstring& name) {
    const size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos) return L"other";
    const std::wstring ext = Lower(name.substr(dot));
    if (preview::IsImageExtension(ext) || preview::IsVectorExtension(ext) || preview::IsMetaFileExtension(ext) ||
        preview::IsFamilyExtension(preview::PreviewFamily::Raw, ext))
        return L"images";
    if (preview::IsVideoExtension(ext)) return L"videos";
    if (preview::IsAudioExtension(ext)) return L"audio";
    if (preview::IsArchiveExtension(ext)) return L"archives";
    if (preview::IsPdfRasterExtension(ext) || preview::IsPsdExtension(ext)) return L"documents";
    if (preview::IsTextExtension(ext)) {
        static const wchar_t* kCode[] = {L".cpp", L".c", L".h", L".hpp", L".cc", L".cxx", L".cs",
                                         L".java", L".js", L".jsx", L".ts", L".tsx", L".py", L".rs",
                                         L".go", L".php", L".sql", L".ps1", L".bat", L".cmd", L".sh",
                                         L".qml", L".cmake", L".html", L".htm", L".css", L".scss"};
        for (const wchar_t* code : kCode)
            if (ext == code) return L"code";
        return L"documents";
    }
    return L"other";
}

// Date "YYYY-MM-DD" to FILETIME (local midnight); false when malformed.
bool ParseDate(const std::string& text, FILETIME& out, bool end_of_day) {
    if (text.size() != 10 || text[4] != '-' || text[7] != '-') return false;
    SYSTEMTIME st{};
    st.wYear = static_cast<WORD>(atoi(text.substr(0, 4).c_str()));
    st.wMonth = static_cast<WORD>(atoi(text.substr(5, 2).c_str()));
    st.wDay = static_cast<WORD>(atoi(text.substr(8, 2).c_str()));
    if (end_of_day) {
        st.wHour = 23;
        st.wMinute = 59;
        st.wSecond = 59;
    }
    FILETIME local{};
    return SystemTimeToFileTime(&st, &local) && LocalFileTimeToFileTime(&local, &out);
}

// "10MB", "1.5 GB", "500k": bytes.
bool ParseSize(const std::string& text, uint64_t& out) {
    if (text.empty()) return false;
    char* end = nullptr;
    const double value = strtod(text.c_str(), &end);
    if (value < 0.0 || end == text.c_str()) return false;
    std::string unit(end);
    while (!unit.empty() && (unit.front() == ' ' || unit.front() == '\t')) unit.erase(0, 1);
    for (char& c : unit) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    double scale = 1.0;
    if (unit.rfind("kb", 0) == 0 || unit.rfind("k", 0) == 0) scale = 1024.0;
    else if (unit.rfind("mb", 0) == 0 || unit.rfind("m", 0) == 0) scale = 1024.0 * 1024.0;
    else if (unit.rfind("gb", 0) == 0 || unit.rfind("g", 0) == 0) scale = 1024.0 * 1024.0 * 1024.0;
    else if (unit.rfind("tb", 0) == 0 || unit.rfind("t", 0) == 0) scale = 1024.0 * 1024.0 * 1024.0 * 1024.0;
    out = static_cast<uint64_t>(value * scale);
    return true;
}

// The find block of run_task: every condition optional.
struct FindSpec {
    std::vector<std::wstring> name_words;
    std::wstring folder;  // empty: the open folder (injected by the caller)
    std::vector<std::wstring> extensions;   // ".pdf"
    std::vector<std::wstring> kind_names;   // images/videos/audio/archives/documents/other
    uint64_t larger_than = 0;
    uint64_t smaller_than = 0;  // 0: unset
    FILETIME after{};
    FILETIME before{};
    bool has_after = false;
    bool has_before = false;

    bool Matches(const fs::DirEntry& e) const {
        if (e.is_dir) return false;
        const std::wstring lower = Lower(e.name);
        for (const std::wstring& word : name_words)
            if (lower.find(word) == std::wstring::npos) return false;
        if (!extensions.empty()) {
            const size_t dot = lower.find_last_of(L'.');
            const std::wstring ext = dot == std::wstring::npos ? std::wstring() : lower.substr(dot);
            if (std::find(extensions.begin(), extensions.end(), ext) == extensions.end()) return false;
        }
        if (!kind_names.empty()) {
            const std::wstring kind = KindOf(e.name);
            if (std::find(kind_names.begin(), kind_names.end(), kind) == kind_names.end()) return false;
        }
        if (larger_than && e.size < larger_than) return false;
        if (smaller_than && e.size > smaller_than) return false;
        const uint64_t modified = (static_cast<uint64_t>(e.mtime.dwHighDateTime) << 32) | e.mtime.dwLowDateTime;
        if (has_after) {
            const uint64_t at = (static_cast<uint64_t>(after.dwHighDateTime) << 32) | after.dwLowDateTime;
            if (modified < at) return false;
        }
        if (has_before) {
            const uint64_t at = (static_cast<uint64_t>(before.dwHighDateTime) << 32) | before.dwLowDateTime;
            if (modified > at) return false;
        }
        return true;
    }
};

uint32_t Crc32(const std::vector<uint8_t>& bytes) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (uint8_t b : bytes) crc = table[(crc ^ b) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

void Put16(std::string& s, uint32_t v) {
    s.push_back(static_cast<char>(v & 0xFF));
    s.push_back(static_cast<char>((v >> 8) & 0xFF));
}
void Put32(std::string& s, uint32_t v) {
    for (int i = 0; i < 4; ++i) s.push_back(static_cast<char>((v >> (8 * i)) & 0xFF));
}

struct ZipEntry {
    std::wstring source;    // file on disk
    std::string zip_path;   // forwards slashes
};

// Writes a store-method zip with correct CRCs; false when a file cannot be read.
bool WriteZipFile(const std::wstring& zip_path, const std::vector<ZipEntry>& entries,
                  const std::atomic<bool>& cancelled, size_t* written) {
    std::string out;
    std::string central;
    size_t count = 0;
    for (const ZipEntry& entry : entries) {
        if (cancelled.load()) return false;
        HANDLE file = CreateFileW(entry.source.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) continue;
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || size.QuadPart > (256ll << 20)) {
            CloseHandle(file);
            continue;
        }
        std::vector<uint8_t> data(static_cast<size_t>(size.QuadPart));
        DWORD read = 0;
        const bool ok = data.empty() ||
                        (ReadFile(file, data.data(), static_cast<DWORD>(data.size()), &read, nullptr) &&
                         read == data.size());
        CloseHandle(file);
        if (!ok) continue;
        const uint32_t crc = Crc32(data);
        const uint32_t local_offset = static_cast<uint32_t>(out.size());
        Put32(out, 0x04034b50);
        Put16(out, 20);
        Put16(out, 0x0800);
        Put16(out, 0);
        Put16(out, 0);
        Put16(out, 0);
        Put32(out, crc);
        Put32(out, static_cast<uint32_t>(data.size()));
        Put32(out, static_cast<uint32_t>(data.size()));
        Put16(out, static_cast<uint32_t>(entry.zip_path.size()));
        Put16(out, 0);
        out += entry.zip_path;
        out.append(reinterpret_cast<const char*>(data.data()), data.size());
        Put32(central, 0x02014b50);
        Put16(central, 20);
        Put16(central, 20);
        Put16(central, 0x0800);
        Put16(central, 0);
        Put16(central, 0);
        Put16(central, 0);
        Put32(central, crc);
        Put32(central, static_cast<uint32_t>(data.size()));
        Put32(central, static_cast<uint32_t>(data.size()));
        Put16(central, static_cast<uint32_t>(entry.zip_path.size()));
        Put16(central, 0);
        Put16(central, 0);
        Put16(central, 0);
        Put16(central, 0);
        Put32(central, 0);
        Put32(central, local_offset);
        central += entry.zip_path;
        ++count;
    }
    if (!count) return false;
    const uint32_t central_offset = static_cast<uint32_t>(out.size());
    out += central;
    Put32(out, 0x06054b50);
    Put16(out, 0);
    Put16(out, 0);
    Put16(out, static_cast<uint32_t>(count));
    Put16(out, static_cast<uint32_t>(count));
    Put32(out, static_cast<uint32_t>(central.size()));
    Put32(out, central_offset);
    Put16(out, 0);
    HANDLE file = CreateFileW(zip_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written_bytes = 0;
    const bool ok = WriteFile(file, out.data(), static_cast<DWORD>(out.size()), &written_bytes, nullptr) &&
                    written_bytes == out.size();
    CloseHandle(file);
    if (written) *written = count;
    return ok;
}

ToolOutcome Fail(std::string code, std::string message) {
    ToolOutcome out;
    out.code = std::move(code);
    out.message = std::move(message);
    return out;
}

}  // namespace

ToolOutcome RunTaskTool(AppState& s, const json::Value& args, const std::atomic<bool>& cancelled) {
    // The conditions.
    FindSpec spec;
    const json::Value* find = args.find("find");
    if (find && find->is_object()) {
        const std::string words = find->get_string("name");
        size_t at = 0;
        while (at < words.size()) {
            const size_t space = words.find(' ', at);
            const std::string word = words.substr(at, space == std::string::npos ? std::string::npos : space - at);
            if (!word.empty()) spec.name_words.push_back(Lower(json::Wide(word)));
            if (space == std::string::npos) break;
            at = space + 1;
        }
        if (const json::Value* exts = find->find("extensions"); exts && exts->is_array())
            for (const auto& ext : exts->items()) {
                std::wstring one = Lower(json::Wide(ext.as_string()));
                if (!one.empty() && one.front() != L'.') one.insert(one.begin(), L'.');
                if (!one.empty()) spec.extensions.push_back(std::move(one));
            }
        if (const json::Value* type = find->find("type"); type && type->is_string()) {
            const std::string kind = type->as_string();
            static const std::map<std::string, std::vector<std::wstring>> kKinds = {
                {"document", {L"documents"}}, {"image", {L"images"}}, {"video", {L"videos"}},
                {"audio", {L"audio"}}, {"archive", {L"archives"}}, {"code", {L"code"}}};
            const auto it = kKinds.find(kind);
            if (it != kKinds.end()) spec.kind_names = it->second;
        }
        ParseSize(find->get_string("larger_than"), spec.larger_than);
        ParseSize(find->get_string("smaller_than"), spec.smaller_than);
        spec.has_after = ParseDate(find->get_string("modified_after"), spec.after, false);
        spec.has_before = ParseDate(find->get_string("modified_before"), spec.before, true);
        spec.folder = json::Wide(find->get_string("folder"));
    }
    if (spec.folder.empty()) return Fail("no_folder", "No folder to search in was given.");
    std::wstring folder;
    if (!ResolveFolderPath(spec.folder, folder) || fs::IsVirtualPath(folder))
        return Fail("bad_folder", "The folder is not an absolute path or a known folder.");

    const std::wstring label = json::Wide(args.get_string("label"));
    const std::wstring noun = json::Wide(args.get_string("noun"));
    std::wstring dest = ResolveDest(json::Wide(args.get_string("dest")));
    if (dest.empty()) return Fail("bad_dest", "The destination is not a folder path or known folder.");
    const std::string group_by = args.get_string("group_by", "none");
    const bool move = args.get_bool("move", true);
    const std::wstring zip_name = json::Wide(args.get_string("zip"));

    // Find the files.
    struct Found {
        std::wstring path, name, group;
        uint64_t size = 0;
    };
    std::vector<Found> found;
    std::vector<std::wstring> queue{folder};
    size_t scanned = 0;
    bool truncated = false;
    for (size_t at = 0; at < queue.size() && !truncated; ++at) {
        if (cancelled.load()) return Fail("cancelled", "Cancelled.");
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
                if (!SkipScanFolder(e.name) && Lower(queue[at]).rfind(Lower(dest), 0) != 0)
                    queue.push_back(Join(queue[at], e.name));
                continue;
            }
            if (!spec.Matches(e)) continue;
            if (found.size() >= kMaxTaskFiles) {
                truncated = true;
                break;
            }
            Found item;
            item.path = Join(queue[at], e.name);
            item.name = e.name;
            item.size = e.size;
            if (group_by == "month") item.group = MonthOf(e.mtime);
            else if (group_by == "year") item.group = YearOf(e.mtime);
            else if (group_by == "type") item.group = KindOf(e.name);
            found.push_back(std::move(item));
        }
    }
    if (found.empty()) return Fail("no_matches", "No file matched the conditions; nothing to do.");
    uint64_t total_bytes = 0;
    for (const Found& f : found) total_bytes += f.size;

    // One card for the whole plan.
    {
        wchar_t title[128]{};
        swprintf_s(title, L"整理 %zu 个文件？", found.size());
        std::wstring message = std::wstring(label.empty() ? (noun.empty() ? L"这些文件" : noun) : label) +
                               L" → " + dest;
        const std::wstring by_label = group_by == "month" ? L"月份" : group_by == "year" ? L"年份" : L"类型";
        if (group_by != "none" && !group_by.empty()) message += L"（按" + by_label + L"分子文件夹）";
        if (!zip_name.empty()) message += L"；打包为 " + zip_name;
        if (!move) message += L"；文件留在原处，只打包";
        std::vector<std::wstring> items;
        for (size_t i = 0; i < found.size() && i < 10; ++i) items.push_back(found[i].name);
        if (found.size() > 10) items.push_back(L"… 还有 " + std::to_wstring(found.size() - 10) + L" 个");
        if (!AiToolConfirm(s, title, message, move ? L"整理" : L"打包", std::move(items), 3, false))
            return Fail("user_denied", "The user declined the task.");
    }

    // Create the folders, then move (one undo group), then zip.
    std::map<std::wstring, std::wstring> group_folders;
    for (const Found& f : found) {
        if (f.group.empty()) continue;
        if (!group_folders.count(f.group)) group_folders[f.group] = Join(dest, f.group);
    }
    if (!group_folders.empty()) CreateDirectoryW(dest.c_str(), nullptr);
    for (const auto& [group, path] : group_folders) (void)group, CreateDirectoryW(path.c_str(), nullptr);
    if (group_folders.empty()) CreateDirectoryW(dest.c_str(), nullptr);

    size_t moved = 0, failed = 0;
    std::vector<std::wstring> final_paths;   // where each file is now
    if (move) {
        // One undo group: every group folder move shares the same group id.
        std::map<std::wstring, std::vector<std::wstring>> by_dest;
        for (const Found& f : found)
            by_dest[f.group.empty() ? dest : group_folders[f.group]].push_back(f.path);
        std::vector<uint64_t> tasks;
        for (auto& [target, sources] : by_dest) {
            ops::OpRequest req;
            req.type = ops::OpType::Move;
            req.sources = std::move(sources);
            req.dest_dir = target;
            req.collision_policy = ops::CollisionPolicy::KeepBoth;
            req.undo_label = L"AI 应用整理";
            tasks.push_back(s.ops.Submit(std::move(req)));
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(10);
        std::vector<bool> done(tasks.size(), false);
        size_t done_count = 0;
        while (done_count < tasks.size() && std::chrono::steady_clock::now() < deadline) {
            for (size_t i = 0; i < tasks.size(); ++i) {
                if (done[i] || tasks[i] == 0) {
                    if (!done[i]) {
                        done[i] = true;
                        ++done_count;
                    }
                    continue;
                }
                if (s.ops.FinalStatus(tasks[i])) {
                    done[i] = true;
                    ++done_count;
                }
            }
            if (done_count < tasks.size()) Sleep(50);
        }
        // Count what landed where: the source is gone from its old path.
        for (const Found& f : found) {
            const std::wstring target = f.group.empty() ? dest : group_folders[f.group];
            const std::wstring now = Join(target, f.name);
            if (GetFileAttributesW(now.c_str()) != INVALID_FILE_ATTRIBUTES) {
                ++moved;
                final_paths.push_back(now);
            } else if (GetFileAttributesW(f.path.c_str()) == INVALID_FILE_ATTRIBUTES) {
                ++failed;  // moved away but not visible: renamed to avoid a clash
            } else {
                ++failed;  // still in place
            }
        }
    } else {
        for (const Found& f : found) final_paths.push_back(f.path);
    }

    bool zip_ok = true;
    uint64_t zip_bytes = 0;
    std::wstring zip_path;
    if (!zip_name.empty()) {
        zip_ok = false;
        std::wstring safe = zip_name;
        for (wchar_t& c : safe)
            if (c == L'\\' || c == L'/' || c == L':' || c == L'*' || c == L'?' || c == L'"' || c == L'<' ||
                c == L'>' || c == L'|')
                c = L'_';
        if (safe.size() < 4 || Lower(safe.substr(safe.size() - 4)) != L".zip") safe += L".zip";
        zip_path = Join(dest, safe);
        std::vector<ZipEntry> entries;
        for (size_t i = 0; i < final_paths.size(); ++i) {
            std::string zip_entry = json::Utf8(found[i].group.empty() ? found[i].name
                                                                      : found[i].group + L"\\" + found[i].name);
            std::replace(zip_entry.begin(), zip_entry.end(), '\\', '/');
            entries.push_back({final_paths[i], std::move(zip_entry)});
        }
        size_t written = 0;
        zip_ok = WriteZipFile(zip_path, entries, cancelled, &written);
        if (zip_ok) {
            WIN32_FILE_ATTRIBUTE_DATA data{};
            if (GetFileAttributesExW(zip_path.c_str(), GetFileExInfoStandard, &data))
                zip_bytes = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
        }
    }

    ToolOutcome out;
    out.data = json::Value::Object();
    out.data.set("found", static_cast<int64_t>(found.size()));
    out.data.set("moved", static_cast<int64_t>(moved));
    out.data.set("failed", static_cast<int64_t>(failed));
    out.data.set("bytes", static_cast<int64_t>(total_bytes));
    out.data.set("dest", json::Utf8(dest));
    out.data.set("truncated", truncated);
    out.ok = true;
    if (!zip_name.empty()) {
        out.data.set("zip_ok", zip_ok);
        out.data.set("zip_path", json::Utf8(zip_path));
        out.data.set("zip_bytes", static_cast<int64_t>(zip_bytes));
    }
    if (failed) {
        out.code = "task_partial";
        out.message = "Some files could not be moved; check the folders.";
    }
    if (!move) out.data.set("left_in_place", true);
    return out;
}

}  // namespace luling::app::ai
