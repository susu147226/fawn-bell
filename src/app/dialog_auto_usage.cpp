#include "dialog_auto_usage.h"

#include "../common/dialog_auto_policy.h"
#include "../dialog_bridge/registration.h"
#include "luling_version.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

namespace luling::app {
namespace {

using dialog_auto::LoadPolicy;
using dialog_auto::Policy;
using dialog_auto::SavePolicy;

struct RawEvent {
    std::wstring exe;
    std::wstring decision;
    std::wstring status;
    long long utc = 0;
};

std::string Utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
                                          static_cast<int>(text.size()), nullptr, 0, nullptr,
                                          nullptr);
    if (bytes <= 0) return {};
    std::string out(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(),
                        bytes, nullptr, nullptr);
    return out;
}

std::wstring FromUtf8(const std::string& text) {
    if (text.empty()) return {};
    const int chars = MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                                          static_cast<int>(text.size()), nullptr, 0);
    if (chars <= 0) return {};
    std::wstring out(static_cast<size_t>(chars), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(),
                        chars);
    return out;
}

std::string JsonEscape(const std::wstring& text) {
    std::string out;
    for (const wchar_t c : text) {
        if (c == L'"' || c == L'\\')
            out += static_cast<char>(c);
        else if (c == L'\n')
            out += "\\n";
        else if (c == L'\r')
            out += "\\r";
        else if (c < 0x20) {
            char buffer[8]{};
            sprintf_s(buffer, "\\u%04x", static_cast<unsigned>(c));
            out += buffer;
        } else {
            out += Utf8(std::wstring(1, c));
        }
    }
    return out;
}

std::string Field(const std::string& line, const char* key) {
    const std::string needle = std::string("\"") + key + "\":\"";
    size_t pos = line.find(needle);
    if (pos == std::string::npos) return {};
    pos += needle.size();
    std::string out;
    for (; pos < line.size() && line[pos] != '"'; ++pos) {
        if (line[pos] == '\\' && pos + 1 < line.size()) {
            ++pos;
            out.push_back(line[pos]);
        } else {
            out.push_back(line[pos]);
        }
    }
    return out;
}

long long IntegerField(const std::string& line, const char* key) {
    const std::string needle = std::string("\"") + key + "\":";
    const size_t pos = line.find(needle);
    if (pos == std::string::npos) return 0;
    return _strtoi64(line.c_str() + pos + needle.size(), nullptr, 10);
}

void CollectEvents(std::vector<RawEvent>& events) {
    const std::wstring directory = dialog_auto::DataDirectory() + L"\\Diagnostics";
    const std::wstring pattern = directory + L"\\dialog-auto-*.jsonl";
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return;
    do {
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const std::wstring path = directory + L"\\" + data.cFileName;
        const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) continue;
        std::string text;
        char buffer[8192]{};
        DWORD read = 0;
        while (ReadFile(file, buffer, sizeof(buffer), &read, nullptr) && read)
            text.append(buffer, read);
        CloseHandle(file);
        size_t start = 0;
        while (start <= text.size()) {
            const size_t end = text.find('\n', start);
            const std::string line =
                text.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (!line.empty()) {
                RawEvent event;
                event.exe = FromUtf8(Field(line, "exe"));
                event.decision = FromUtf8(Field(line, "decision"));
                event.status = FromUtf8(Field(line, "status"));
                event.utc = IntegerField(line, "utc");
                if (!event.exe.empty()) events.push_back(std::move(event));
            }
            if (end == std::string::npos) break;
            start = end + 1;
        }
    } while (FindNextFileW(find, &data));
    FindClose(find);
}

std::wstring StatusToken(const RawEvent& event) {
    if (event.decision == L"picker") return L"taken";
    if (event.decision == L"native" && event.status == L"blocked") return L"blocked";
    if (event.decision == L"native" &&
        (event.status == L"failed" || event.status == L"timeout" ||
         event.status == L"unsupported" || event.status == L"materialize"))
        return L"fallback";
    return L"system";
}

bool IsFailure(const RawEvent& event) { return StatusToken(event) == L"fallback"; }

} // namespace

DialogUsageSnapshot LoadDialogUsage() {
    DialogUsageSnapshot snapshot;
    Policy policy = LoadPolicy();
    snapshot.compat = policy.compat;
    snapshot.recording = policy.Verbose();

    std::vector<RawEvent> events;
    CollectEvents(events);
    const long long now = static_cast<long long>(std::time(nullptr));
    const long long recent = now - 24 * 60 * 60;

    for (const auto& event : events) {
        auto it = std::find_if(snapshot.apps.begin(), snapshot.apps.end(),
                               [&](const DialogAppUsage& app) {
                                   return _wcsicmp(app.exe.c_str(), event.exe.c_str()) == 0;
                               });
        if (it == snapshot.apps.end()) {
            DialogAppUsage app;
            app.exe = event.exe;
            snapshot.apps.push_back(std::move(app));
            it = snapshot.apps.end() - 1;
        }
        it->attempts += 1;
        if (event.utc >= it->last_utc) {
            it->last_utc = event.utc;
            it->last_token = StatusToken(event);
        }
        if (event.utc >= recent && IsFailure(event)) it->fallbacks += 1;
    }

    // Automatic per-app fallback: an app that failed the picker repeatedly
    // gets the native dialog until the user restores it in settings.
    bool policy_changed = false;
    for (auto& app : snapshot.apps) {
        if (app.exe.empty() || _wcsicmp(app.exe.c_str(), L"luling.exe") == 0) continue;
        app.blocked = dialog_auto::IsBlocked(policy, app.exe);
        if (!app.blocked && app.fallbacks >= 3) {
            policy.blocked.push_back(app.exe);
            app.blocked = true;
            policy_changed = true;
        }
    }
    if (policy_changed) {
        std::wstring ignored;
        SavePolicy(policy, ignored);
    }

    std::sort(snapshot.apps.begin(), snapshot.apps.end(),
              [](const DialogAppUsage& left, const DialogAppUsage& right) {
                  return left.last_utc > right.last_utc;
              });
    return snapshot;
}

bool SetDialogAutoCompat(bool compat, std::wstring& error) {
    Policy policy = LoadPolicy();
    policy.compat = compat;
    return SavePolicy(policy, error);
}

bool SetDialogAutoRecording(bool on, std::wstring& error) {
    Policy policy = LoadPolicy();
    policy.verbose_until = on ? static_cast<long long>(std::time(nullptr)) + 10 * 60 : 0;
    return SavePolicy(policy, error);
}

bool RestoreDialogAutoApp(const std::wstring& exe, std::wstring& error) {
    Policy policy = LoadPolicy();
    policy.blocked.erase(
        std::remove_if(policy.blocked.begin(), policy.blocked.end(),
                       [&](const std::wstring& name) { return _wcsicmp(name.c_str(), exe.c_str()) == 0; }),
        policy.blocked.end());
    return SavePolicy(policy, error);
}

bool ExportDialogAutoReport(std::wstring& path, std::wstring& error) {
    const auto state = dialog_auto::Inspect();
    const auto foreign = dialog_auto::DetectForeignBridge();
    const Policy policy = LoadPolicy();
    const DialogUsageSnapshot usage = LoadDialogUsage();

    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t stamp[32]{};
    swprintf_s(stamp, L"%04u%02u%02u-%02u%02u%02u", now.wYear, now.wMonth, now.wDay, now.wHour,
               now.wMinute, now.wSecond);
    const std::wstring filename = std::wstring(L"Luling-Dialog-Report-") + stamp + L".json";

    PWSTR desktop = nullptr;
    std::wstring directory;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop)) && desktop) {
        directory = desktop;
        CoTaskMemFree(desktop);
    }
    if (directory.empty()) directory = dialog_auto::DataDirectory();
    if (directory.empty()) {
        error = L"no report directory";
        return false;
    }
    const std::wstring full_path = directory + L"\\" + filename;

    std::string status_text = "unknown";
    switch (state.status) {
        case dialog_auto::Status::Enabled: status_text = "enabled"; break;
        case dialog_auto::Status::Disabled: status_text = "disabled"; break;
        case dialog_auto::Status::Conflict: status_text = "conflict"; break;
        case dialog_auto::Status::ForeignBridge: status_text = "foreign-bridge"; break;
        case dialog_auto::Status::MissingDll: status_text = "missing-dll"; break;
        case dialog_auto::Status::PathMismatch: status_text = "path-mismatch"; break;
        case dialog_auto::Status::Error: status_text = "error"; break;
    }

    std::string text = "{\n  \"schema\": 1,\n  \"version\": \"";
    text += LULING_VERSION_STRING_A;
    text += "\",\n  \"generated_utc\": ";
    text += std::to_string(static_cast<long long>(std::time(nullptr)));
    text += ",\n  \"registration\": {\"status\": \"";
    text += status_text;
    text += "\", \"dll\": \"";
    text += JsonEscape(state.dll_path);
    text += "\", \"detail\": \"";
    text += JsonEscape(state.detail);
    text += "\"},\n  \"foreign_bridge\": {\"active\": ";
    text += foreign.active ? "true" : "false";
    text += ", \"product\": \"";
    text += JsonEscape(foreign.product);
    text += "\"},\n  \"policy\": {\"compat\": ";
    text += policy.compat ? "true" : "false";
    text += ", \"recording\": ";
    text += policy.Verbose() ? "true" : "false";
    text += ", \"blocked\": [";
    for (size_t i = 0; i < policy.blocked.size(); ++i) {
        if (i) text += ", ";
        text += "\"" + JsonEscape(policy.blocked[i]) + "\"";
    }
    text += "]},\n  \"apps\": [";
    for (size_t i = 0; i < usage.apps.size(); ++i) {
        const auto& app = usage.apps[i];
        if (i) text += ",";
        text += "\n    {\"exe\": \"" + JsonEscape(app.exe) + "\", \"attempts\": " +
                std::to_string(app.attempts) + ", \"fallbacks_24h\": " +
                std::to_string(app.fallbacks) + ", \"last\": \"" +
                JsonEscape(app.last_token) + "\", \"last_utc\": " +
                std::to_string(app.last_utc) + ", \"blocked\": " +
                (app.blocked ? "true" : "false") + "}";
    }
    text += "\n  ]\n}\n";

    const HANDLE file = CreateFileW(full_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = L"cannot write the report";
        return false;
    }
    DWORD written = 0;
    const bool ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written,
                              nullptr) &&
                    written == text.size();
    CloseHandle(file);
    if (!ok) {
        error = L"cannot write the report";
        return false;
    }
    path = full_path;
    return true;
}

} // namespace luling::app
