#include <windows.h>
#include <objbase.h>
#include <shobjidl.h>

#include <cstdio>
#include <cwchar>

// Opens CLSID_FileOpenDialog through normal COM activation. With the takeover
// registered this must show Luling's picker instead of the system dialog.
int wmain() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IFileOpenDialog* dialog = nullptr;
    HRESULT result = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&dialog));
    if (FAILED(result) || !dialog) {
        std::wprintf(L"create failed %08lx\n", result);
        CoUninitialize();
        return 1;
    }
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM);
    dialog->SetTitle(L"Luling takeover test");
    COMDLG_FILTERSPEC filters[] = {{L"Text files", L"*.txt"}, {L"All files", L"*.*"}};
    dialog->SetFileTypes(2, filters);
    result = dialog->Show(nullptr);
    std::wprintf(L"show=%08lx\n", result);
    if (SUCCEEDED(result)) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item)) && item) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                std::wprintf(L"picked=%ls\n", path);
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dialog->Release();
    CoUninitialize();
    return SUCCEEDED(result) ? 0 : 1;
}
