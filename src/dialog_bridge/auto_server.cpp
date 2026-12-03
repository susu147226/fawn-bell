#include "dialog_proxy.h"
#include "registration.h"

#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <wrl/client.h>

#include <atomic>
#include <iterator>
#include <new>
#include <string>

namespace {

using Microsoft::WRL::ComPtr;

HMODULE g_module = nullptr;

using GetClassObjectFn = HRESULT(WINAPI*)(REFCLSID, REFIID, void**);

GetClassObjectFn NativeEntry() {
    static GetClassObjectFn entry = [] {
        wchar_t directory[MAX_PATH]{};
        if (!GetSystemDirectoryW(directory, MAX_PATH)) return static_cast<GetClassObjectFn>(nullptr);
        const std::wstring path = std::wstring(directory) + L"\\comdlg32.dll";
        HMODULE module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) return static_cast<GetClassObjectFn>(nullptr);
        return reinterpret_cast<GetClassObjectFn>(GetProcAddress(module, "DllGetClassObject"));
    }();
    return entry;
}

std::wstring ModulePath() {
    if (!g_module) return {};
    wchar_t path[32768]{};
    const DWORD size =
        GetModuleFileNameW(g_module, path, static_cast<DWORD>(std::size(path)));
    return std::wstring(path, size);
}

class Factory final : public IClassFactory {
public:
    Factory(ComPtr<IClassFactory> native, bool save)
        : native_(std::move(native)), save_(save) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** output) noexcept override {
        if (!output) return E_POINTER;
        *output = nullptr;
        if (iid != IID_IUnknown && iid != IID_IClassFactory) return E_NOINTERFACE;
        *output = static_cast<IClassFactory*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() noexcept override {
        const ULONG count = --references_;
        if (!count) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID iid,
                                             void** output) noexcept override {
        if (output) *output = nullptr;
        if (!native_) return E_UNEXPECTED;
        if (!output) return E_POINTER;
        HRESULT created = E_FAIL;
        try {
            created = native_->CreateInstance(outer, iid, output);
        } catch (...) {
            if (output) *output = nullptr;
            return E_FAIL;
        }
        if (FAILED(created) || outer || !*output) return created;
        // Apps may activate the class through IFileDialog or IUnknown rather
        // than the open/save-specific interface; all of them must get the
        // proxy, otherwise the takeover silently disappears for that app.
        if (iid != IID_IUnknown && iid != IID_IModalWindow && iid != IID_IFileDialog &&
            !(save_ ? iid == IID_IFileSaveDialog : iid == IID_IFileOpenDialog))
            return created;
        ComPtr<IUnknown> native_object;
        native_object.Attach(static_cast<IUnknown*>(*output));
        void* wrapped = nullptr;
        const HRESULT result =
            save_ ? luling::dialog_bridge::CreateSaveDialogProxy(native_object.Get(), iid, &wrapped)
                  : luling::dialog_bridge::CreateDialogProxy(native_object.Get(), iid, &wrapped);
        if (SUCCEEDED(result) && wrapped) {
            *output = wrapped;
            return created;
        }
        *output = native_object.Detach();
        return created;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) noexcept override {
        return native_ ? native_->LockServer(lock) : E_UNEXPECTED;
    }

private:
    ~Factory() = default;
    std::atomic<ULONG> references_{1};
    ComPtr<IClassFactory> native_;
    bool save_ = false;
};

HRESULT NativeClassObject(REFCLSID clsid, REFIID iid, void** output) {
    const auto entry = NativeEntry();
    if (!entry) return CLASS_E_CLASSNOTAVAILABLE;
    return entry(clsid, iid, output);
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = instance;
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}

extern "C" HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void** output) {
    if (!output) return E_POINTER;
    *output = nullptr;
    const bool save = clsid == CLSID_FileSaveDialog;
    if (!save && clsid != CLSID_FileOpenDialog) return CLASS_E_CLASSNOTAVAILABLE;
    if (!luling::dialog_auto::IsEnabledForPath(ModulePath()))
        return NativeClassObject(clsid, iid, output);
    if (iid != IID_IUnknown && iid != IID_IClassFactory)
        return NativeClassObject(clsid, iid, output);

    void* native = nullptr;
    const HRESULT result = NativeClassObject(clsid, IID_IClassFactory, &native);
    if (FAILED(result) || !native) return result;
    ComPtr<IClassFactory> factory;
    factory.Attach(static_cast<IClassFactory*>(native));
    auto* proxy = new (std::nothrow) Factory(std::move(factory), save);
    if (!proxy) return E_OUTOFMEMORY;
    const HRESULT queried = proxy->QueryInterface(iid, output);
    proxy->Release();
    return FAILED(queried) ? CLASS_E_CLASSNOTAVAILABLE : result;
}

extern "C" HRESULT WINAPI DllCanUnloadNow() { return S_FALSE; }
