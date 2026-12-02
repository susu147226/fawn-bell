#pragma once

#include <windows.h>

#include <cwchar>
#include <iterator>
#include <string>

namespace luling::dialog_bridge {

// One line per Show, per calling process. No paths or file names: the log is
// for answering "why did this program stay native" without leaking content.
// %LOCALAPPDATA%\Luling\Diagnostics\dialog-auto-<pid>.jsonl
inline void LogDialogShow(const wchar_t* decision, const wchar_t* status, int operation,
                          const wchar_t* request_hex) noexcept {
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
    wchar_t line[512]{};
    const int written = swprintf_s(line, L"{\"req\":\"%ls\",\"op\":%d,\"decision\":\"%ls\",\"status\":\"%ls\"}\r\n",
                                   request_hex ? request_hex : L"", operation,
                                   decision ? decision : L"", status ? status : L"");
    if (written > 0) {
        // ASCII only, so a byte copy is a valid UTF-8 line.
        char utf8[512]{};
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
