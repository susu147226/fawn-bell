#include "dialog_auto_mode.h"

#include "../dialog_bridge/registration.h"

#include <windows.h>

#include <string>

namespace luling::app {
namespace {

std::wstring Describe(luling::dialog_auto::Status status) {
    switch (status) {
        case luling::dialog_auto::Status::Enabled: return L"enabled";
        case luling::dialog_auto::Status::Disabled: return L"disabled";
        case luling::dialog_auto::Status::Conflict: return L"conflict";
        case luling::dialog_auto::Status::MissingDll: return L"missing";
        case luling::dialog_auto::Status::PathMismatch: return L"mismatch";
        case luling::dialog_auto::Status::Error: return L"error";
    }
    return L"error";
}

void WriteResult(const std::wstring& path, const std::wstring& text) {
    if (!path.empty()) {
        FILE* file = nullptr;
        if (_wfopen_s(&file, path.c_str(), L"wb") == 0 && file) {
            fwrite(text.data(), sizeof(wchar_t), text.size(), file);
            fclose(file);
        }
    }
    std::wstring line = text + L"\n";
    fwrite(line.c_str(), sizeof(wchar_t), line.size(), stdout);
}

} // namespace

int RunDialogAutoCommand(int argc, wchar_t** argv) {
    if (argc < 1) return 2;
    std::wstring command = argv[0];
    std::wstring argument;
    std::wstring out;
    for (int i = 1; i < argc; ++i) {
        if (wcscmp(argv[i], L"--out") == 0 && i + 1 < argc) {
            out = argv[++i];
        } else if (argument.empty()) {
            argument = argv[i];
        }
    }

    std::wstring text;
    if (command == L"--dialog-auto-enable") {
        std::wstring error;
        text = luling::dialog_auto::Enable(argument, error) ? L"enabled" : L"error: " + error;
    } else if (command == L"--dialog-auto-disable") {
        std::wstring error;
        text = luling::dialog_auto::Disable(error) ? L"disabled" : L"error: " + error;
    } else if (command == L"--dialog-auto-status") {
        const auto state = luling::dialog_auto::Inspect();
        text = Describe(state.status);
        if (!state.detail.empty()) text += L" " + state.detail;
        if (!state.dll_path.empty()) text += L" " + state.dll_path;
    } else {
        return 2;
    }
    WriteResult(out, text);
    return 0;
}

} // namespace luling::app
