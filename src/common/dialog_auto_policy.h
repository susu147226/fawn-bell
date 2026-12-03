#pragma once

#include <windows.h>

#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>

namespace luling::dialog_auto {

// Per-user policy shared by the app and the in-process takeover DLL. The
// file is small and rewritten only from the app, so the DLL reads it on
// demand instead of keeping process-lifetime state.
struct Policy {
    bool compat = true;
    // Epoch seconds; 0 means recording is off.
    long long verbose_until = 0;
    std::vector<std::wstring> blocked;

    bool Verbose() const {
        return verbose_until > static_cast<long long>(std::time(nullptr));
    }
};

inline std::wstring DataDirectory() {
    wchar_t buffer[32768]{};
    const DWORD length =
        GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, static_cast<DWORD>(std::size(buffer)));
    if (!length || length >= std::size(buffer)) return {};
    return std::wstring(buffer, length) + L"\\Luling";
}

inline std::wstring PolicyPath() {
    const std::wstring dir = DataDirectory();
    return dir.empty() ? std::wstring() : dir + L"\\dialog_auto_policy.ini";
}

inline std::string ToUtf8(const std::wstring& text) {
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

inline std::wstring FromUtf8(const std::string& text) {
    if (text.empty()) return {};
    const int chars = MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                                          static_cast<int>(text.size()), nullptr, 0);
    if (chars <= 0) return {};
    std::wstring out(static_cast<size_t>(chars), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(),
                        chars);
    return out;
}

inline bool IsBlocked(const Policy& policy, const std::wstring& exe) {
    for (const auto& name : policy.blocked)
        if (_wcsicmp(name.c_str(), exe.c_str()) == 0) return true;
    return false;
}

inline Policy LoadPolicy() {
    Policy policy;
    const std::wstring path = PolicyPath();
    if (path.empty()) return policy;
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return policy;
    std::string text;
    char buffer[4096]{};
    DWORD read = 0;
    while (ReadFile(file, buffer, sizeof(buffer), &read, nullptr) && read)
        text.append(buffer, read);
    CloseHandle(file);

    size_t start = 0;
    while (start <= text.size()) {
        const size_t end = text.find('\n', start);
        std::string line = text.substr(start, end == std::string::npos ? std::string::npos
                                                                       : end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.compare(0, 7, "compat=") == 0)
            policy.compat = line.substr(7) != "0";
        else if (line.compare(0, 14, "verbose_until=") == 0)
            policy.verbose_until = _strtoi64(line.c_str() + 14, nullptr, 10);
        else if (line.compare(0, 8, "blocked=") == 0) {
            std::wstring name = FromUtf8(line.substr(8));
            if (!name.empty()) policy.blocked.push_back(std::move(name));
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return policy;
}

inline bool SavePolicy(const Policy& policy, std::wstring& error) {
    const std::wstring dir = DataDirectory();
    if (dir.empty()) {
        error = L"no local data directory";
        return false;
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    std::string text = "compat=";
    text += policy.compat ? "1" : "0";
    text += "\nverbose_until=";
    text += std::to_string(policy.verbose_until);
    text += "\n";
    for (const auto& name : policy.blocked) {
        text += "blocked=";
        text += ToUtf8(name);
        text += "\n";
    }
    const std::wstring path = PolicyPath();
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = L"cannot write the dialog policy";
        return false;
    }
    DWORD written = 0;
    const bool ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written,
                              nullptr) &&
                    written == text.size();
    CloseHandle(file);
    if (!ok) error = L"cannot write the dialog policy";
    return ok;
}

inline std::wstring CurrentProcessExeName() {
    wchar_t path[32768]{};
    DWORD size = static_cast<DWORD>(std::size(path));
    if (!QueryFullProcessImageNameW(GetCurrentProcess(), 0, path, &size)) return {};
    std::wstring text(path, size);
    const size_t slash = text.find_last_of(L"\\/");
    return slash == std::wstring::npos ? text : text.substr(slash + 1);
}

} // namespace luling::dialog_auto
