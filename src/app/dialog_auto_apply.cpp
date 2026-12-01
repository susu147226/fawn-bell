#include "dialog_auto_apply.h"

#include "../dialog_bridge/registration.h"

#include <windows.h>

#include <iterator>

namespace luling::app {
namespace {

std::wstring ExecutableDir() {
    wchar_t path[32768]{};
    const DWORD size = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    std::wstring text(path, size);
    const size_t slash = text.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : text.substr(0, slash + 1);
}

} // namespace

std::wstring DialogAutoDllPath() {
    const std::wstring dir = ExecutableDir();
    if (dir.empty()) return {};
    // A loaded DLL cannot be replaced in place, so the installer keeps one
    // immutable directory per build; pick the highest name.
    const std::wstring bridge = dir + L"DialogBridge\\";
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW((bridge + L"*").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        std::wstring found;
        do {
            if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            if (data.cFileName[0] == L'.') continue;
            const std::wstring candidate =
                bridge + data.cFileName + L"\\" + dialog_auto::kDllName;
            if (GetFileAttributesW(candidate.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
            if (found.empty() || _wcsicmp(candidate.c_str(), found.c_str()) > 0)
                found = candidate;
        } while (FindNextFileW(find, &data));
        FindClose(find);
        if (!found.empty()) return found;
    }
    return dir + dialog_auto::kDllName;
}

bool ApplyDialogTakeover(bool enable, std::wstring& error) {
    const auto state = dialog_auto::Inspect();
    if (enable) {
        const std::wstring dll = DialogAutoDllPath();
        if (dll.empty() || GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES) {
            error = L"LulingDialogAuto64.dll not found";
            return false;
        }
        if (state.status == dialog_auto::Status::Enabled &&
            _wcsicmp(state.dll_path.c_str(), dll.c_str()) == 0)
            return true;
        return dialog_auto::Enable(dll, error);
    }
    if (state.status == dialog_auto::Status::Disabled) return true;
    return dialog_auto::Disable(error);
}

} // namespace luling::app
