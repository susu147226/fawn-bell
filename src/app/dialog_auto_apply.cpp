#include "dialog_auto_apply.h"

#include "../dialog_bridge/dialog_proxy.h"
#include "../dialog_bridge/registration.h"

#include <windows.h>
#include <shobjidl.h>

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

std::wstring ExecutablePath() {
    const std::wstring dir = ExecutableDir();
    return dir.empty() ? std::wstring() : dir + L"luling.exe";
}

// The bridge DLL only reports its marker when it was actually the registered
// class object. Exit codes: 0 = takeover active, 3 = native fallback, 4 = error.
bool ProbeTakeover(std::wstring& error) {
    const std::wstring exe = ExecutablePath();
    if (exe.empty() || GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        error = L"the Luling program file is missing";
        return false;
    }
    std::wstring command = L"\"" + exe + L"\" --dialog-auto-probe";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, ExecutableDir().c_str(), &startup, &info)) {
        error = L"cannot start the dialog bridge check";
        return false;
    }
    CloseHandle(info.hThread);
    const DWORD waited = WaitForSingleObject(info.hProcess, 12000);
    DWORD code = 4;
    if (waited == WAIT_OBJECT_0) GetExitCodeProcess(info.hProcess, &code);
    if (waited != WAIT_OBJECT_0) TerminateProcess(info.hProcess, 4);
    CloseHandle(info.hProcess);
    if (waited == WAIT_TIMEOUT) {
        error = L"the dialog bridge check timed out";
        return false;
    }
    if (code == 0) return true;
    error = code == 3 ? L"the registered class is not the Luling bridge"
                      : L"the dialog bridge could not be created";
    return false;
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
    if (enable) {
        const std::wstring dll = DialogAutoDllPath();
        if (dll.empty() || GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES) {
            error = L"LulingDialogAuto64.dll not found";
            return false;
        }
        // Enable is idempotent: it re-checks the DLL and foreign bridges even
        // when the registration already looks right.
        if (!dialog_auto::Enable(dll, error)) return false;
        if (ProbeTakeover(error)) return true;
        // The class object did not come back as ours. Put the system back to
        // the native dialog before reporting the failure.
        std::wstring ignored;
        dialog_auto::Disable(ignored);
        return false;
    }
    // Disable is idempotent and removes only our own keys; this also cleans a
    // half-written CLSID left behind while the configuration says disabled.
    return dialog_auto::Disable(error);
}

} // namespace luling::app
