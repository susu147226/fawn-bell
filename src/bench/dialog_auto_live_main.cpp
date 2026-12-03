#include <windows.h>
#include <objbase.h>
#include <shobjidl.h>

#include <cstdio>
#include <cwchar>

// Opens CLSID_FileOpenDialog through normal COM activation. With the takeover
// registered this must show Luling's picker instead of the system dialog.
// Pass "save" to exercise CLSID_FileSaveDialog / IFileSaveDialog instead.
int wmain(int argc, wchar_t** argv) {
    const bool save = argc > 1 && _wcsicmp(argv[1], L"save") == 0;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IFileDialog* dialog = nullptr;
    HRESULT result = save
        ? CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                           IID_PPV_ARGS(reinterpret_cast<IFileSaveDialog**>(&dialog)))
        : CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                           IID_PPV_ARGS(reinterpret_cast<IFileOpenDialog**>(&dialog)));
    if (FAILED(result) || !dialog) {
        std::wprintf(L"create failed %08lx\n", result);
        CoUninitialize();
        return 1;
    }
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM);
    dialog->SetTitle(save ? L"Luling save test" : L"Luling takeover test");
    COMDLG_FILTERSPEC filters[] = {{L"Text files", L"*.txt"}, {L"All files", L"*.*"}};
    dialog->SetFileTypes(2, filters);
    if (save) {
        dialog->SetFileName(L"luling-save-test.txt");
        dialog->SetDefaultExtension(L"txt");
    }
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
