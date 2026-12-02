// ai_tools_cleanup.cpp - find_cleanup (ai_tools_cleanup.h), after Pulse's
// space cleanup: only the user's own folders are scanned, and each
// suggestion says why it is safe to clear — an installer whose program is
// installed, an archive whose extracted folder sits beside it, a "- Copy" of
// a file next to the original, untouched temp files, old videos (off by
// default), plus empty folders and 0-byte files. Read-only; deleting is the
// user's confirmation through delete_files, which recycles.
#include "ai_tools_cleanup.h"

#include "ai_tools.h"

#include "../common/json_value.h"
#include "../common/localization.h"
#include "../fs/fs_enum.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <exception>
#include <string>
#include <vector>

namespace luling::app::ai {
namespace {

constexpr size_t kMaxScanned = 120000;
constexpr uint64_t kTimeBudgetMs = 8000;
constexpr size_t kMaxItemsPerKind = 60;
constexpr uint64_t kOldVideoBytes = 100ull * 1024 * 1024;
constexpr uint32_t kOldVideoDays = 180;

enum class CleanKind {
    Installer,
    Extracted,
    Copy,
    Temp,
    OldVideo,
    EmptyFolder,
    EmptyFile,
    Count,
};

struct CleanItem {
    std::wstring path;
    uint64_t bytes = 0;
    uint32_t days = 0;
    std::wstring arg;   // installer: the program; extracted: the folder; copy: the original
};

struct CleanCategory {
    std::vector<CleanItem> items;
    uint64_t bytes = 0;
    bool default_on = true;
};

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
    return folder + L"\\" + name;
}

std::wstring TrimRoot(std::wstring path) {
    while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
    return path;
}

std::wstring Leaf(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

std::wstring Parent(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

std::wstring Extension(const std::wstring& name) {
    const size_t dot = name.find_last_of(L'.');
    return dot == std::wstring::npos || dot == 0 ? std::wstring() : Lower(name.substr(dot));
}

bool ForbiddenRoot(const std::wstring& root) {
    const std::wstring path = TrimRoot(root);
    if (path.size() == 2 && path[1] == L':') return true;
    if (path.size() == 3 && path[1] == L':' && path[2] == L'\\') return true;
    const wchar_t* known[] = {L"WINDIR", L"ProgramFiles", L"ProgramFiles(x86)", L"ProgramData",
                              L"SystemRoot"};
    for (const wchar_t* var : known) {
        wchar_t value[MAX_PATH] = {};
        const DWORD n = GetEnvironmentVariableW(var, value, ARRAYSIZE(value));
        if (n == 0 || n >= ARRAYSIZE(value)) continue;
        if (SameNoCase(path, TrimRoot(value).c_str())) return true;
    }
    return false;
}

bool SkipScanFolder(const std::wstring& name) {
    return SameNoCase(name, L"$Recycle.Bin") || SameNoCase(name, L"System Volume Information") ||
           SameNoCase(name, L"$WinREAgent") || SameNoCase(name, L"Recovery") ||
           SameNoCase(name, L"Windows") || SameNoCase(name, L"Program Files") ||
           SameNoCase(name, L"Program Files (x86)") || SameNoCase(name, L"ProgramData") ||
           SameNoCase(name, L"node_modules");
}

bool IsTempName(const std::wstring& name) {
    const std::wstring lower = Lower(name);
    if (lower.size() >= 4 && lower.ends_with(L".tmp")) return true;
    if (lower.size() >= 5 && lower.compare(lower.size() - 5, 5, L".temp") == 0) return true;
    if (lower.starts_with(L"~$") || lower.starts_with(L".~lock.")) return true;
    return false;
}

bool IsVideoExt(const std::wstring& ext) {
    static const wchar_t* kVideo[] = {L".mp4", L".mkv", L".mov", L".avi", L".wmv", L".m4v",
                                      L".ts", L".m2ts", L".flv", L".webm", L".mpg", L".mpeg"};
    for (const wchar_t* one : kVideo)
        if (ext == one) return true;
    return false;
}

uint64_t FileTimeValue(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

uint32_t AgeDays(const FILETIME& ft) {
    const uint64_t stamp = FileTimeValue(ft);
    if (!stamp) return 0;
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const uint64_t current = FileTimeValue(now);
    if (current <= stamp) return 0;
    return static_cast<uint32_t>((current - stamp) / (10000000ull * 86400ull));
}

bool OlderThan(const FILETIME& ft, uint64_t hundred_ns) {
    const uint64_t stamp = FileTimeValue(ft);
    if (!stamp) return false;
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const uint64_t current = FileTimeValue(now);
    return current > stamp && current - stamp > hundred_ns;
}

// "IMG_2041 (1).jpg", "report - 副本.pdf", "a - Copy.txt": the original's
// name beside it, or empty (after Pulse's OriginalName).
std::wstring OriginalName(const std::wstring& name) {
    const size_t dot = name.find_last_of(L'.');
    std::wstring stem = dot == std::wstring::npos || dot == 0 ? name : name.substr(0, dot);
    const std::wstring ext = dot == std::wstring::npos || dot == 0 ? std::wstring() : name.substr(dot);
    std::wstring base;
    if (stem.size() > 3 && stem.back() == L')') {
        const size_t open = stem.find_last_of(L'(');
        if (open != std::wstring::npos && open + 2 < stem.size() &&
            std::all_of(stem.begin() + static_cast<std::ptrdiff_t>(open + 1), stem.end() - 1,
                        [](wchar_t ch) { return iswdigit(ch) != 0; })) {
            base = stem.substr(0, open);
            while (!base.empty() && base.back() == L' ') base.pop_back();
        }
    }
    for (const wchar_t* suffix : {L" - 副本", L" - Copy", L" - 复制", L"副本", L" copy"}) {
        const std::wstring sf = suffix;
        if (base.empty() && stem.size() > sf.size() &&
            Lower(stem.substr(stem.size() - sf.size())) == Lower(sf))
            base = stem.substr(0, stem.size() - sf.size());
    }
    return base.empty() ? std::wstring() : base + ext;
}

// Lowercase letters and digits only, for comparing installer names.
std::wstring Squash(const std::wstring& text) {
    std::wstring out;
    for (wchar_t c : Lower(text))
        if ((c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9')) out.push_back(c);
    return out;
}

// DisplayNames under the Uninstall keys (per machine and per user).
std::vector<std::wstring> InstalledProgramNames() {
    std::vector<std::wstring> names;
    const struct {
        HKEY root;
        const wchar_t* path;
    } keys[] = {
        {HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall"},
        {HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall"},
        {HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall"},
    };
    for (const auto& key : keys) {
        HKEY uninstall = nullptr;
        if (RegOpenKeyExW(key.root, key.path, 0, KEY_READ, &uninstall) != ERROR_SUCCESS) continue;
        for (DWORD index = 0;; ++index) {
            wchar_t sub[256] = {};
            DWORD len = ARRAYSIZE(sub);
            if (RegEnumKeyExW(uninstall, index, sub, &len, nullptr, nullptr, nullptr, nullptr) !=
                ERROR_SUCCESS)
                break;
            HKEY app = nullptr;
            if (RegOpenKeyExW(uninstall, sub, 0, KEY_READ, &app) != ERROR_SUCCESS) continue;
            wchar_t display[512] = {};
            DWORD bytes = sizeof(display);
            DWORD type = 0;
            if (RegQueryValueExW(app, L"DisplayName", nullptr, &type,
                                 reinterpret_cast<BYTE*>(display), &bytes) == ERROR_SUCCESS &&
                (type == REG_SZ || type == REG_EXPAND_SZ)) {
                std::wstring name = Squash(display);
                if (name.size() >= 4) names.push_back(std::move(name));
            }
            RegCloseKey(app);
        }
        RegCloseKey(uninstall);
    }
    return names;
}

bool InstallerOfInstalledProgram(const std::wstring& file_stem,
                                 const std::vector<std::wstring>& programs) {
    std::wstring stem = Squash(file_stem);
    for (const wchar_t* noise : {L"setup", L"installer", L"install", L"64bit", L"32bit", L"x64",
                                 L"x86"}) {
        const std::wstring token = noise;
        if (stem.size() > token.size() + 2 && stem.ends_with(token))
            stem = stem.substr(0, stem.size() - token.size());
    }
    if (stem.size() < 4) return false;
    for (const std::wstring& name : programs) {
        if (name.size() < 4) continue;
        if (stem.find(name) != std::wstring::npos || name.find(stem) != std::wstring::npos)
            return true;
    }
    return false;
}

bool DirHasFiles(const std::wstring& folder) {
    std::vector<fs::DirEntry> entries;
    try {
        fs::EnumerateDirectory(folder, entries);
    } catch (const std::exception&) {
        return false;
    }
    for (const fs::DirEntry& e : entries)
        if (!e.is_dir) return true;
    return false;
}

struct KindOptions {
    bool installers = true;
    bool extracted = true;
    bool copies = true;
    bool temp = true;
    bool old_videos = false;
    bool empty_folders = true;
    bool empty_files = true;
};

bool ParseKinds(const json::Value& args, KindOptions& kinds) {
    const json::Value* list = args.find("kinds");
    if (!list) return true;
    if (!list->is_array() || list->size() == 0) return false;
    kinds = KindOptions{};
    kinds.installers = kinds.extracted = kinds.copies = kinds.temp = false;
    kinds.old_videos = kinds.empty_folders = kinds.empty_files = false;
    for (const json::Value& raw : list->items()) {
        const std::string kind = raw.as_string();
        if (kind == "installers") kinds.installers = true;
        else if (kind == "extracted") kinds.extracted = true;
        else if (kind == "copies") kinds.copies = true;
        else if (kind == "temp") kinds.temp = true;
        else if (kind == "old_videos") kinds.old_videos = true;
        else if (kind == "empty_folders") kinds.empty_folders = true;
        else if (kind == "empty_files") kinds.empty_files = true;
        else return false;
    }
    return kinds.installers || kinds.extracted || kinds.copies || kinds.temp || kinds.old_videos ||
           kinds.empty_folders || kinds.empty_files;
}

json::Value ItemsArray(CleanCategory& category, size_t limit, bool& truncated,
                       const char* reason_key) {
    json::Value items = json::Value::Array();
    for (size_t i = 0; i < category.items.size() && i < limit; ++i) {
        const CleanItem& item = category.items[i];
        json::Value row = json::Value::Object();
        row.set("path", json::Utf8(item.path));
        row.set("bytes", static_cast<int64_t>(item.bytes));
        if (item.days) row.set("days", static_cast<int64_t>(item.days));
        if (!item.arg.empty() && reason_key) row.set(reason_key, json::Utf8(item.arg));
        items.push(std::move(row));
    }
    if (category.items.size() > limit) truncated = true;
    return items;
}

json::Value GroupObject(const char* kind, const wchar_t* zh, const wchar_t* en, bool default_on,
                        CleanCategory& category, size_t limit, bool& truncated,
                        const char* reason_key) {
    json::Value group = json::Value::Object();
    group.set("kind", kind);
    group.set("title", json::Utf8(l10n::Pick(zh, en)));
    group.set("files", static_cast<int64_t>(category.items.size()));
    group.set("bytes", static_cast<int64_t>(category.bytes));
    group.set("default_on", default_on);
    group.set("items", ItemsArray(category, limit, truncated, reason_key));
    return group;
}

}  // namespace

ToolOutcome RunFindCleanup(const json::Value& args, const std::atomic<bool>& cancelled) {
    ToolOutcome out;
    std::vector<std::wstring> roots;
    auto add_root = [&](const std::wstring& raw) {
        std::wstring folder;
        if (!ResolveFolderPath(raw, folder)) return false;
        const std::wstring trimmed = TrimRoot(folder);
        if (ForbiddenRoot(trimmed)) {
            out.code = "too_broad";
            out.message = "Do not review a whole drive or a system folder (Windows, Program Files, "
                          "ProgramData). Name a user folder such as Downloads or Videos.";
            return false;
        }
        if (std::find(roots.begin(), roots.end(), trimmed) == roots.end()) roots.push_back(trimmed);
        return true;
    };
    if (const json::Value* folders = args.find("folders"); folders && folders->is_array()) {
        for (const json::Value& raw : folders->items()) {
            if (!add_root(json::Wide(raw.as_string()))) return out;
        }
    } else if (const json::Value* folder = args.find("folder"); folder && folder->is_string()) {
        if (!add_root(json::Wide(folder->as_string()))) return out;
    }
    if (roots.empty()) {
        out.code = "no_folders";
        out.message = "Give the folders to review (use get_state for the open folder).";
        return out;
    }
    KindOptions kinds;
    if (!ParseKinds(args, kinds)) {
        out.code = "bad_kinds";
        out.message = "kinds must list installers, extracted, copies, temp, old_videos, "
                      "empty_folders or empty_files.";
        return out;
    }

    const ULONGLONG start = GetTickCount64();
    const std::vector<std::wstring> programs = kinds.installers ? InstalledProgramNames()
                                                                : std::vector<std::wstring>();
    std::vector<CleanCategory> cats(static_cast<size_t>(CleanKind::Count));
    cats[static_cast<size_t>(CleanKind::OldVideo)].default_on = false;
    auto add_item = [&](CleanKind kind, CleanItem item) {
        CleanCategory& cat = cats[static_cast<size_t>(kind)];
        cat.bytes += item.bytes;
        cat.items.push_back(std::move(item));
    };

    std::vector<std::wstring> queue = roots;
    uint64_t scanned = 0, dirs = 0, files = 0, total_bytes = 0;
    bool truncated = false;
    for (size_t at = 0; at < queue.size() && !truncated; ++at) {
        if (cancelled.load()) {
            out.code = "cancelled";
            out.message = "Cancelled.";
            return out;
        }
        if (GetTickCount64() - start > kTimeBudgetMs) {
            truncated = true;
            break;
        }
        std::vector<fs::DirEntry> entries;
        fs::EnumerationOptions options;
        options.cancelled = [&cancelled] { return cancelled.load(); };
        bool read = true;
        try {
            fs::EnumerateDirectory(queue[at], entries, options);
        } catch (const std::exception&) {
            read = false;
        }
        if (!read) continue;
        if (entries.empty()) {
            if (kinds.empty_folders && std::find(roots.begin(), roots.end(), queue[at]) == roots.end()) {
                CleanItem item;
                item.path = queue[at];
                add_item(CleanKind::EmptyFolder, std::move(item));
            }
            continue;
        }
        ++dirs;
        for (const fs::DirEntry& e : entries) {
            if (++scanned > kMaxScanned) {
                truncated = true;
                break;
            }
            const std::wstring full = e.full_path.empty() ? JoinLeaf(queue[at], e.name) : e.full_path;
            if (e.is_dir) {
                if (e.is_reparse || e.cloud_recall || SkipScanFolder(e.name)) continue;
                queue.push_back(full);
                continue;
            }
            ++files;
            total_bytes += e.size;
            if (e.attrs & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_REPARSE_POINT))
                continue;
            CleanItem item;
            item.path = full;
            item.bytes = e.size;
            item.days = AgeDays(e.mtime);
            const std::wstring ext = Extension(e.name);
            if (kinds.empty_files && e.size == 0 && OlderThan(e.mtime, 10ull * 60 * 10000000ull))
                add_item(CleanKind::EmptyFile, item);
            if (kinds.temp && IsTempName(e.name) && OlderThan(e.mtime, 60ull * 60 * 10000000ull))
                add_item(CleanKind::Temp, item);
            if (kinds.installers && (ext == L".exe" || ext == L".msi") &&
                InstallerOfInstalledProgram(e.name.substr(0, e.name.size() - ext.size()), programs)) {
                CleanItem installer = item;
                installer.arg = e.name;
                add_item(CleanKind::Installer, std::move(installer));
            }
            if (kinds.copies) {
                const std::wstring original = OriginalName(e.name);
                if (!original.empty()) {
                    const std::wstring original_path = JoinLeaf(queue[at], original);
                    if (GetFileAttributesW(original_path.c_str()) != INVALID_FILE_ATTRIBUTES) {
                        CleanItem copy = item;
                        copy.arg = original;
                        add_item(CleanKind::Copy, std::move(copy));
                    }
                }
            }
            if (kinds.extracted && (ext == L".zip" || ext == L".7z" || ext == L".rar")) {
                const std::wstring stem = e.name.substr(0, e.name.size() - ext.size());
                std::wstring folder = JoinLeaf(queue[at], stem);
                DWORD attrs = GetFileAttributesW(folder.c_str());
                if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
                    // "pack (1).zip" was extracted to "pack".
                    const std::wstring original = OriginalName(stem + L".x");
                    if (!original.empty()) {
                        folder = JoinLeaf(queue[at], original.substr(0, original.size() - 2));
                        attrs = GetFileAttributesW(folder.c_str());
                    }
                }
                if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) &&
                    !(attrs & FILE_ATTRIBUTE_REPARSE_POINT) && DirHasFiles(folder)) {
                    CleanItem archive = item;
                    archive.arg = Leaf(folder);
                    add_item(CleanKind::Extracted, std::move(archive));
                }
            }
            if (kinds.old_videos && IsVideoExt(ext) && e.size >= kOldVideoBytes &&
                item.days >= kOldVideoDays)
                add_item(CleanKind::OldVideo, item);
        }
    }
    if (cancelled.load()) {
        out.code = "cancelled";
        out.message = "Cancelled.";
        return out;
    }

    json::Value groups = json::Value::Array();
    auto emit = [&](CleanKind kind, const char* id, const wchar_t* zh, const wchar_t* en,
                    const char* reason) {
        CleanCategory& cat = cats[static_cast<size_t>(kind)];
        if (cat.items.empty() && !cats[static_cast<size_t>(kind)].default_on) return;
        groups.push(GroupObject(id, zh, en, cat.default_on, cat, kMaxItemsPerKind, truncated, reason));
    };
    if (kinds.installers) emit(CleanKind::Installer, "installers", L"安装包", L"Installers", "program");
    if (kinds.extracted) emit(CleanKind::Extracted, "extracted", L"已解压的压缩包", L"Extracted archives", "folder");
    if (kinds.copies) emit(CleanKind::Copy, "copies", L"重复副本", L"Copies", "original");
    if (kinds.temp) emit(CleanKind::Temp, "temp", L"临时文件", L"Temporary files", nullptr);
    if (kinds.old_videos)
        emit(CleanKind::OldVideo, "old_videos", L"很久没动的视频", L"Old videos", nullptr);
    if (kinds.empty_folders)
        emit(CleanKind::EmptyFolder, "empty_folders", L"空文件夹", L"Empty folders", nullptr);
    if (kinds.empty_files)
        emit(CleanKind::EmptyFile, "empty_files", L"0 字节文件", L"Zero-byte files", nullptr);

    uint64_t reclaimable = 0;
    for (size_t i = 0; i < cats.size(); ++i)
        if (cats[i].default_on) reclaimable += cats[i].bytes;

    out.data = json::Value::Object();
    json::Value folder_list = json::Value::Array();
    for (const std::wstring& root : roots) folder_list.push(json::Utf8(root));
    out.data.set("folders", std::move(folder_list));
    json::Value scanned_obj = json::Value::Object();
    scanned_obj.set("entries", static_cast<int64_t>(scanned));
    scanned_obj.set("folders", static_cast<int64_t>(dirs));
    scanned_obj.set("files", static_cast<int64_t>(files));
    scanned_obj.set("bytes", static_cast<int64_t>(total_bytes));
    out.data.set("scanned", std::move(scanned_obj));
    out.data.set("groups", std::move(groups));
    out.data.set("reclaimable_bytes", static_cast<int64_t>(reclaimable));
    out.data.set("truncated", truncated);
    out.data.set("hint", json::Utf8(l10n::Pick(
        L"这是只读结果。把要清的绝对路径交给 delete_files（默认移到回收站，用户在卡片上确认）；"
        L"old_videos 默认不建议，问过用户再动。",
        L"Read-only. Pass the paths to clear to delete_files (Recycle Bin; the user confirms on a card); "
        L"old_videos is off by default, ask the user before touching it.")));
    out.ok = true;
    return out;
}

}  // namespace luling::app::ai
