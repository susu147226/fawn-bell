#pragma once

#include <windows.h>

#include <ctime>
#include <cwchar>
#include <iterator>
#include <string>

namespace luling::dialog_bridge {

// One line per Show, per calling process. No file paths or file names: the
// log is for answering "why did this program stay native" without leaking
// content. The executable name is included so the settings page can list
// per-app results.
// %LOCALAPPDATA%\Luling\Diagnostics\dialog-auto-<pid>.jsonl
inline void LogDialogShow(const wchar_t* decision, const wchar_t* status, int operation,
                          const wchar_t* request_hex, const wchar_t* exe = nullptr,
                          unsigned long long elapsed_ms = 0,
                          const wchar_t* detail = nullptr) noexcept {
    wchar_t local_app_data[32768]{};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app_data,
                                                 static_cast<DWORD>(std::size(local_app_data)));
    if (!length || length >= std::size(local_app_data)) return;
    std::wstring directory = std::wstring(local_app_data) + L"\\Luling\\Diagnostics";
    CreateDirectoryW((std::wstring(local_app_data) + L"\\Luling").c_str(), nullptr);
    CreateDirectoryW(directory.c_str(), nullptr);
    const std::wstring path =
        directory + L"\\dialog-auto-" + std::to_wstring(GetCurrentProcessId()) + L".jsonl";
    const HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    wchar_t line[1024]{};
    const int written = swprintf_s(
        line,
        L"{\"utc\":%lld,\"pid\":%lu,\"exe\":\"%ls\",\"req\":\"%ls\",\"op\":%d,"
        L"\"decision\":\"%ls\",\"status\":\"%ls\",\"ms\":%llu,\"detail\":\"%ls\"}\r\n",
        static_cast<long long>(std::time(nullptr)), GetCurrentProcessId(),
        exe ? exe : L"", request_hex ? request_hex : L"", operation,
        decision ? decision : L"", status ? status : L"", elapsed_ms,
        detail ? detail : L"");
    if (written > 0) {
        char utf8[1536]{};
        const int bytes = WideCharToMultiByte(CP_UTF8, 0, line, written, utf8, sizeof(utf8),
                                              nullptr, nullptr);
        if (bytes > 0) {
            DWORD ignored = 0;
            WriteFile(file, utf8, static_cast<DWORD>(bytes), &ignored, nullptr);
        }
    }
    CloseHandle(file);
}

} // namespace luling::dialog_bridge
