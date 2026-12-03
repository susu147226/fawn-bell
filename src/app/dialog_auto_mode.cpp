#include "dialog_auto_mode.h"

#include "../dialog_bridge/dialog_proxy.h"
#include "../dialog_bridge/registration.h"

#include <windows.h>
#include <objbase.h>
#include <shobjidl.h>

#include <string>

namespace luling::app {
namespace {

std::wstring Describe(luling::dialog_auto::Status status) {
    switch (status) {
        case luling::dialog_auto::Status::Enabled: return L"enabled";
        case luling::dialog_auto::Status::Disabled: return L"disabled";
        case luling::dialog_auto::Status::Conflict: return L"conflict";
        case luling::dialog_auto::Status::ForeignBridge: return L"conflict";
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
    } else if (command == L"--dialog-auto-foreign") {
        const auto foreign = luling::dialog_auto::DetectForeignBridge();
        text = foreign.active ? L"foreign " + foreign.product : L"none";
        if (!foreign.detail.empty()) text += L" (" + foreign.detail + L")";
    } else {
        return 2;
    }
    WriteResult(out, text);
    return 0;
}

int RunDialogAutoProbe() {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) return 4;
    const bool uninitialize = initialized == S_OK || initialized == S_FALSE;
    int result = 0;
    const CLSID classes[] = {CLSID_FileOpenDialog, CLSID_FileSaveDialog};
    const IID interfaces[] = {IID_IFileOpenDialog, IID_IFileSaveDialog};
    for (int i = 0; i < 2; ++i) {
        IUnknown* object = nullptr;
        if (FAILED(CoCreateInstance(classes[i], nullptr, CLSCTX_INPROC_SERVER, interfaces[i],
                                    reinterpret_cast<void**>(&object))) ||
            !object) {
            result = 3;
            break;
        }
        IUnknown* marker = nullptr;
        const HRESULT queried = object->QueryInterface(luling::dialog_bridge::kMarkerIid,
                                                       reinterpret_cast<void**>(&marker));
        if (SUCCEEDED(queried) && marker)
            marker->Release();
        else
            result = 3;
        object->Release();
        if (result) break;
    }
    if (uninitialize) CoUninitialize();
    return result;
}

int RunDialogAutoTest(int argc, wchar_t** argv) {
    const bool save = argc > 0 && _wcsicmp(argv[0], L"save") == 0;
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) return 2;
    const bool uninitialize = initialized == S_OK || initialized == S_FALSE;
    const CLSID clsid = save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog;
    const IID iid = save ? IID_IFileSaveDialog : IID_IFileOpenDialog;
    IFileDialog* dialog = nullptr;
    HRESULT result = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, iid,
                                      reinterpret_cast<void**>(&dialog));
    int code = 2;
    if (SUCCEEDED(result) && dialog) {
        dialog->SetTitle(L"Luling dialog test");
        if (save) {
            IFileSaveDialog* save_dialog = nullptr;
            if (SUCCEEDED(dialog->QueryInterface(IID_PPV_ARGS(&save_dialog))) && save_dialog) {
                save_dialog->SetFileName(L"luling-test.txt");
                save_dialog->SetDefaultExtension(L"txt");
                save_dialog->Release();
            }
        }
        result = dialog->Show(nullptr);
        dialog->Release();
        code = result == HRESULT_FROM_WIN32(ERROR_CANCELLED) ? 1
             : SUCCEEDED(result) ? 0 : 2;
    }
    if (uninitialize) CoUninitialize();
    return code;
}

} // namespace luling::app
