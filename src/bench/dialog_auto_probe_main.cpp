#include <windows.h>
#include <objbase.h>
#include <shobjidl.h>

#include <cstdio>

// Loads LulingDialogAuto64.dll directly (no CLSID registration) and asks it
// for the open dialog factory. With takeover disabled this must behave like
// the native factory: DllGetClassObject returns the comdlg32 class object.
int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        std::printf("usage: luling_dialog_auto_probe <dll>\n");
        return 2;
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    HMODULE dll = LoadLibraryW(argv[1]);
    if (!dll) {
        std::printf("load failed %lu\n", GetLastError());
        return 1;
    }
    using GetClassObjectFn = HRESULT(WINAPI*)(REFCLSID, REFIID, void**);
    const auto get_class_object =
        reinterpret_cast<GetClassObjectFn>(GetProcAddress(dll, "DllGetClassObject"));
    if (!get_class_object) {
        std::printf("DllGetClassObject missing\n");
        FreeLibrary(dll);
        return 1;
    }
    IClassFactory* factory = nullptr;
    HRESULT result = get_class_object(CLSID_FileOpenDialog, IID_IClassFactory,
                                      reinterpret_cast<void**>(&factory));
    std::printf("get class object=%08lx factory=%p\n", result, static_cast<void*>(factory));
    if (FAILED(result) || !factory) {
        FreeLibrary(dll);
        CoUninitialize();
        return 1;
    }
    IFileOpenDialog* dialog = nullptr;
    result = factory->CreateInstance(nullptr, IID_IFileOpenDialog,
                                     reinterpret_cast<void**>(&dialog));
    std::printf("create instance=%08lx dialog=%p\n", result, static_cast<void*>(dialog));
    if (dialog) dialog->Release();
    factory->Release();
    FreeLibrary(dll);
    CoUninitialize();
    return FAILED(result) ? 1 : 0;
}
