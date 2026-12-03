#include "dialog_log.h"
#include "dialog_proxy.h"

#include "../common/dialog_auto_policy.h"
#include "../ipc/picker_client.h"
#include "../ipc/picker_protocol.h"
#include "registration.h"

#include <shlobj_core.h>
#include <shlwapi.h>
#include <shtypes.h>
#include <wrl/client.h>

#include <atomic>
#include <cstring>
#include <iterator>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace luling::dialog_bridge {
namespace {

using Microsoft::WRL::ComPtr;

constexpr FILEOPENDIALOGOPTIONS kSupportedOptions =
    FOS_PICKFOLDERS | FOS_ALLOWMULTISELECT | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST |
    FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | FOS_FORCESHOWHIDDEN;

std::wstring DisplayPath(IShellItem* item) {
    if (!item) return {};
    wchar_t* path = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || !path) return {};
    std::wstring text(path);
    CoTaskMemFree(path);
    return text;
}

HRESULT ItemFromPath(const std::wstring& path, IShellItem** output) {
    return SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(output));
}

// A save target usually does not exist yet, and the shell folder refuses to
// parse a missing name. SHSimpleIDListFromPath builds a PIDL for the intended
// path without touching disk; that is what the native save dialog returns.
HRESULT SaveItemFromPath(const std::wstring& path, IShellItem** output) {
    PIDLIST_ABSOLUTE pidl = SHSimpleIDListFromPath(path.c_str());
    if (!pidl) return E_FAIL;
    const HRESULT result = SHCreateItemFromIDList(pidl, IID_PPV_ARGS(output));
    CoTaskMemFree(pidl);
    return result;
}

HRESULT ArrayFromPaths(const std::vector<std::wstring>& paths, IShellItemArray** output) {
    std::vector<PIDLIST_ABSOLUTE> pidls;
    for (const auto& path : paths) {
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (SUCCEEDED(SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr)) && pidl)
            pidls.push_back(pidl);
    }
    HRESULT result = E_FAIL;
    if (!pidls.empty()) {
        std::vector<LPCITEMIDLIST> raw;
        raw.reserve(pidls.size());
        for (PIDLIST_ABSOLUTE pidl : pidls) raw.push_back(reinterpret_cast<LPCITEMIDLIST>(pidl));
        result = SHCreateShellItemArrayFromIDLists(static_cast<UINT>(raw.size()), raw.data(),
                                                   output);
    }
    for (PIDLIST_ABSOLUTE pidl : pidls) CoTaskMemFree(pidl);
    return result;
}

std::u16string ToUtf16(const std::wstring& text) {
    std::u16string out;
    out.reserve(text.size());
    for (const wchar_t c : text) out.push_back(static_cast<char16_t>(c));
    return out;
}

std::wstring ModulePath() {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&ModulePath), &module))
        return {};
    wchar_t path[32768]{};
    const DWORD size = GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)));
    return std::wstring(path, size);
}

std::wstring ParentDirectory(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

std::wstring ExecutablePath() {
    const std::wstring dll = ModulePath();
    if (dll.empty()) return {};
    const std::wstring directory = ParentDirectory(dll);
    if (directory.empty()) return {};
    const auto exists = [](const std::wstring& path) {
        const DWORD attributes = GetFileAttributesW(path.c_str());
        return attributes != INVALID_FILE_ATTRIBUTES &&
               (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
    };
    // A build/test copy keeps luling.exe beside the DLL. The installed bridge
    // lives in <install>\DialogBridge\<version>\ and the app two levels up.
    std::wstring candidate = directory + L"\\luling.exe";
    if (exists(candidate)) return candidate;
    std::wstring parent = ParentDirectory(directory);
    for (int level = 0; level < 2 && !parent.empty(); ++level) {
        candidate = parent + L"\\luling.exe";
        if (exists(candidate)) return candidate;
        parent = ParentDirectory(parent);
    }
    return directory + L"\\luling.exe";
}

ipc::picker::RequestId MakeRequestId() {
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) return {1};
    ipc::picker::RequestId id{};
    std::memcpy(id.data(), &guid, id.size());
    bool any = false;
    for (const auto byte : id) any = any || byte;
    if (!any) id[0] = 1;
    return id;
}

std::wstring RequestHex(const ipc::picker::RequestId& id) {
    std::wstring hex;
    wchar_t part[3]{};
    for (const auto byte : id) {
        swprintf_s(part, L"%02x", byte);
        hex += part;
    }
    return hex;
}

class DialogProxy final : public IFileOpenDialog {
public:
    explicit DialogProxy(ComPtr<IFileOpenDialog> native) : native_(std::move(native)) {}

    DialogProxy(const DialogProxy&) = delete;
    DialogProxy& operator=(const DialogProxy&) = delete;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** output) noexcept override {
        if (!output) return E_POINTER;
        *output = nullptr;
        if (iid == IID_IUnknown || iid == IID_IModalWindow || iid == IID_IFileDialog ||
            iid == IID_IFileOpenDialog || iid == kMarkerIid) {
            *output = static_cast<IFileOpenDialog*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() noexcept override {
        const ULONG count = --references_;
        if (!count) delete this;
        return count;
    }

    HRESULT STDMETHODCALLTYPE Show(HWND owner) noexcept override {
        if (!native_) return E_UNEXPECTED;
        const unsigned long long started = GetTickCount64();
        const std::wstring exe = dialog_auto::CurrentProcessExeName();
        const auto policy = dialog_auto::LoadPolicy();
        const auto request_id = MakeRequestId();
        const std::wstring request_hex = RequestHex(request_id);
        const bool enabled = dialog_auto::IsEnabledForPath(ModulePath());
        const bool blocked = dialog_auto::IsBlocked(policy, exe);
        const wchar_t* verbose = policy.Verbose()
            ? (hard_native_ ? L"hard-native" : soft_native_ ? L"soft-native" : L"picker")
            : nullptr;
        if (!enabled || hard_native_ || blocked || (soft_native_ && !policy.compat)) {
            const wchar_t* reason = !enabled ? L"disabled" : blocked ? L"blocked"
                                   : hard_native_ ? L"contract" : L"compat";
            LogDialogShow(L"native", reason, 0, request_hex.c_str(), exe.c_str(),
                          GetTickCount64() - started, verbose);
            return native_->Show(owner);
        }

        const auto request = BuildRequest();
        if (!request) {
            LogDialogShow(L"native", L"contract", 0, request_hex.c_str(), exe.c_str(),
                          GetTickCount64() - started);
            return native_->Show(owner);
        }
        const int operation = static_cast<int>(request->operation);

        HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE cancel = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!done || !cancel) {
            if (done) CloseHandle(done);
            if (cancel) CloseHandle(cancel);
            return native_->Show(owner);
        }
        ipc::picker::PickerClientOutcome outcome;
        std::thread worker([&] {
            try {
                outcome = ipc::picker::RunPickerClientDetailed(
                    ExecutablePath(), ipc::picker::Message{request_id, *request}, owner,
                    cancel);
            } catch (...) {
            }
            SetEvent(done);
        });
        bool quit = false;
        for (;;) {
            HANDLE handles[2]{done, cancel};
            const DWORD wait = MsgWaitForMultipleObjectsEx(2, handles, 100, QS_ALLINPUT,
                                                           MWMO_INPUTAVAILABLE);
            if (wait == WAIT_OBJECT_0) break;
            if (wait == WAIT_FAILED) {
                SetEvent(cancel);
                break;
            }
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                if (message.message == WM_QUIT) {
                    PostQuitMessage(static_cast<int>(message.wParam));
                    quit = true;
                    SetEvent(cancel);
                } else {
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
            }
        }
        worker.join();
        CloseHandle(done);
        CloseHandle(cancel);
        if (quit) return HRESULT_FROM_WIN32(ERROR_CANCELLED);

        const auto* response = std::get_if<ipc::picker::Response>(&outcome.response.body);
        const wchar_t* failure = L"failed";
        if (response && response->status == ipc::picker::Status::Unsupported)
            failure = L"unsupported";
        else if (response && response->error_source == ipc::picker::ErrorSource::Win32 &&
                 response->error_code == ERROR_TIMEOUT)
            failure = L"timeout";
        if (!response) {
            LogDialogShow(L"native", failure, operation, request_hex.c_str(), exe.c_str(),
                          GetTickCount64() - started);
            return native_->Show(owner);
        }
        if (response->status == ipc::picker::Status::Cancelled) {
            LogDialogShow(L"picker", L"cancelled", operation, request_hex.c_str(), exe.c_str(),
                          GetTickCount64() - started);
            return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        }
        if (response->status != ipc::picker::Status::Accepted) {
            LogDialogShow(L"native", failure, operation, request_hex.c_str(), exe.c_str(),
                          GetTickCount64() - started);
            return native_->Show(owner);
        }

        std::vector<std::wstring> paths;
        for (const auto& path : response->paths) {
            std::wstring wide;
            wide.reserve(path.size());
            for (const char16_t c : path) wide.push_back(static_cast<wchar_t>(c));
            paths.push_back(std::move(wide));
        }
        if (paths.empty()) {
            LogDialogShow(L"native", L"failed", operation, request_hex.c_str(), exe.c_str(),
                          GetTickCount64() - started);
            return native_->Show(owner);
        }
        ComPtr<IShellItem> item;
        if (FAILED(ItemFromPath(paths.front(), &item)) || !item) {
            LogDialogShow(L"native", L"materialize", operation, request_hex.c_str(), exe.c_str(),
                          GetTickCount64() - started);
            return native_->Show(owner);
        }
        ComPtr<IShellItemArray> items;
        if (FAILED(ArrayFromPaths(paths, &items)) || !items) {
            LogDialogShow(L"native", L"materialize", operation, request_hex.c_str(), exe.c_str(),
                          GetTickCount64() - started);
            return native_->Show(owner);
        }
        paths_ = std::move(paths);
        item_ = std::move(item);
        items_ = std::move(items);
        filter_index_ = response->filter_index + 1;
        LogDialogShow(L"picker", L"accepted", operation, request_hex.c_str(), exe.c_str(),
                      GetTickCount64() - started);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetFileTypes(UINT count, const COMDLG_FILTERSPEC* filters) noexcept override {
        filter_labels_.clear();
        filter_patterns_.clear();
        if (count && filters) {
            for (UINT i = 0; i < count; ++i) {
                filter_labels_.emplace_back(filters[i].pszName ? filters[i].pszName : L"");
                filter_patterns_.emplace_back(filters[i].pszSpec ? filters[i].pszSpec : L"");
            }
        }
        return native_->SetFileTypes(count, filters);
    }
    HRESULT STDMETHODCALLTYPE SetFileTypeIndex(UINT index) noexcept override {
        filter_index_ = index;
        return native_->SetFileTypeIndex(index);
    }
    HRESULT STDMETHODCALLTYPE GetFileTypeIndex(UINT* index) noexcept override {
        if (item_ || items_) {
            if (!index) return E_POINTER;
            *index = filter_index_;
            return S_OK;
        }
        return native_->GetFileTypeIndex(index);
    }
    HRESULT STDMETHODCALLTYPE Advise(IFileDialogEvents* events, DWORD* cookie) noexcept override {
        // Events cannot cross the picker pipe; keep the native dialog.
        hard_native_ = true;
        return native_->Advise(events, cookie);
    }
    HRESULT STDMETHODCALLTYPE Unadvise(DWORD cookie) noexcept override {
        return native_->Unadvise(cookie);
    }
    HRESULT STDMETHODCALLTYPE SetOptions(FILEOPENDIALOGOPTIONS options) noexcept override {
        options_ = options;
        // Extra flags are ignored while compat mode is on; without it the
        // native dialog keeps the caller's exact semantics.
        if (options & ~kSupportedOptions) soft_native_ = true;
        return native_->SetOptions(options);
    }
    HRESULT STDMETHODCALLTYPE GetOptions(FILEOPENDIALOGOPTIONS* options) noexcept override {
        return native_->GetOptions(options);
    }
    HRESULT STDMETHODCALLTYPE SetDefaultFolder(IShellItem* folder) noexcept override {
        initial_folder_ = DisplayPath(folder);
        return native_->SetDefaultFolder(folder);
    }
    HRESULT STDMETHODCALLTYPE SetFolder(IShellItem* folder) noexcept override {
        initial_folder_ = DisplayPath(folder);
        return native_->SetFolder(folder);
    }
    HRESULT STDMETHODCALLTYPE GetFolder(IShellItem** folder) noexcept override {
        if (item_ && folder) {
            const std::wstring path = DisplayPath(item_.Get());
            const size_t slash = path.find_last_of(L"\\/");
            if (slash != std::wstring::npos) {
                const std::wstring parent = path.substr(0, slash);
                if (SUCCEEDED(ItemFromPath(parent, folder)) && *folder) return S_OK;
            }
        }
        return native_->GetFolder(folder);
    }
    HRESULT STDMETHODCALLTYPE GetCurrentSelection(IShellItem** item) noexcept override {
        if (item_) {
            if (!item) return E_POINTER;
            return item_.CopyTo(item);
        }
        return native_->GetCurrentSelection(item);
    }
    HRESULT STDMETHODCALLTYPE SetFileName(LPCWSTR name) noexcept override {
        filename_ = name ? name : L"";
        return native_->SetFileName(name);
    }
    HRESULT STDMETHODCALLTYPE GetFileName(LPWSTR* name) noexcept override {
        if (item_ && name) {
            const std::wstring path = DisplayPath(item_.Get());
            const wchar_t* leaf = PathFindFileNameW(path.c_str());
            return SHStrDupW(leaf ? leaf : L"", name);
        }
        return native_->GetFileName(name);
    }
    HRESULT STDMETHODCALLTYPE SetTitle(LPCWSTR title) noexcept override {
        title_ = title ? title : L"";
        return native_->SetTitle(title);
    }
    HRESULT STDMETHODCALLTYPE SetOkButtonLabel(LPCWSTR label) noexcept override {
        soft_native_ = true;
        return native_->SetOkButtonLabel(label);
    }
    HRESULT STDMETHODCALLTYPE SetFileNameLabel(LPCWSTR label) noexcept override {
        soft_native_ = true;
        return native_->SetFileNameLabel(label);
    }
    HRESULT STDMETHODCALLTYPE GetResult(IShellItem** item) noexcept override {
        if (item_) {
            if (!item) return E_POINTER;
            return item_.CopyTo(item);
        }
        return native_->GetResult(item);
    }
    HRESULT STDMETHODCALLTYPE AddPlace(IShellItem* place, FDAP disposition) noexcept override {
        soft_native_ = true;
        return native_->AddPlace(place, disposition);
    }
    HRESULT STDMETHODCALLTYPE SetDefaultExtension(LPCWSTR extension) noexcept override {
        default_extension_ = extension ? extension : L"";
        return native_->SetDefaultExtension(extension);
    }
    HRESULT STDMETHODCALLTYPE Close(HRESULT result) noexcept override {
        return native_->Close(result);
    }
    HRESULT STDMETHODCALLTYPE SetClientGuid(REFGUID guid) noexcept override {
        soft_native_ = true;
        return native_->SetClientGuid(guid);
    }
    HRESULT STDMETHODCALLTYPE ClearClientData() noexcept override {
        soft_native_ = true;
        return native_->ClearClientData();
    }
    HRESULT STDMETHODCALLTYPE SetFilter(IShellItemFilter* filter) noexcept override {
        hard_native_ = true;
        return native_->SetFilter(filter);
    }
    HRESULT STDMETHODCALLTYPE GetResults(IShellItemArray** items) noexcept override {
        if (items_) {
            if (!items) return E_POINTER;
            return items_.CopyTo(items);
        }
        return native_->GetResults(items);
    }
    HRESULT STDMETHODCALLTYPE GetSelectedItems(IShellItemArray** items) noexcept override {
        return GetResults(items);
    }

private:
    std::optional<ipc::picker::Request> BuildRequest() const {
        const bool folder = (options_ & FOS_PICKFOLDERS) != 0;
        ipc::picker::Request request;
        request.operation = folder ? ipc::picker::Operation::PickFolder
                                   : ipc::picker::Operation::OpenFiles;
        request.required_capabilities = folder ? ipc::picker::Folder : ipc::picker::Open;
        if (!folder) {
            for (size_t i = 0; i < filter_patterns_.size(); ++i) {
                if (filter_patterns_[i].empty()) continue;
                const std::wstring& label = filter_labels_[i].empty() ? filter_patterns_[i]
                                                                      : filter_labels_[i];
                request.filters.push_back({ToUtf16(label), ToUtf16(filter_patterns_[i])});
            }
            if (!request.filters.empty()) {
                request.required_capabilities |= ipc::picker::Filters;
                request.filter_index =
                    filter_index_ > 0 && filter_index_ <= request.filters.size() ? filter_index_ - 1 : 0;
            }
            if (options_ & FOS_ALLOWMULTISELECT) {
                request.required_capabilities |= ipc::picker::MultiSelect;
                request.options |= ipc::picker::AllowMultiSelect;
            }
        }
        if (options_ & FOS_FORCESHOWHIDDEN) request.options |= ipc::picker::ShowHidden;
        request.initial_directory = ToUtf16(initial_folder_);
        request.filename = ToUtf16(filename_);
        request.default_extension = ToUtf16(default_extension_);
        if (!title_.empty()) {
            request.required_capabilities |= ipc::picker::DialogLabels;
            request.label_flags |= ipc::picker::LabelTitle;
            request.title = ToUtf16(title_);
        }
        return request;
    }

    std::atomic<ULONG> references_{1};
    ComPtr<IFileOpenDialog> native_;
    bool hard_native_ = false;
    bool soft_native_ = false;
    FILEOPENDIALOGOPTIONS options_ = 0;
    UINT filter_index_ = 0;
    std::vector<std::wstring> filter_labels_;
    std::vector<std::wstring> filter_patterns_;
    std::wstring initial_folder_;
    std::wstring filename_;
    std::wstring title_;
    std::wstring default_extension_;
    std::vector<std::wstring> paths_;
    ComPtr<IShellItem> item_;
    ComPtr<IShellItemArray> items_;
};

constexpr FILEOPENDIALOGOPTIONS kSaveSupportedOptions =
    FOS_OVERWRITEPROMPT | FOS_NOCHANGEDIR | FOS_PATHMUSTEXIST | FOS_FORCEFILESYSTEM |
    FOS_FORCESHOWHIDDEN | FOS_NOREADONLYRETURN | FOS_STRICTFILETYPES;

class SaveDialogProxy final : public IFileSaveDialog {
public:
    explicit SaveDialogProxy(ComPtr<IFileSaveDialog> native) : native_(std::move(native)) {}

    SaveDialogProxy(const SaveDialogProxy&) = delete;
    SaveDialogProxy& operator=(const SaveDialogProxy&) = delete;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** output) noexcept override {
        if (!output) return E_POINTER;
        *output = nullptr;
        if (iid == IID_IUnknown || iid == IID_IModalWindow || iid == IID_IFileDialog ||
            iid == IID_IFileSaveDialog || iid == kMarkerIid) {
            *output = static_cast<IFileSaveDialog*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() noexcept override {
        const ULONG count = --references_;
        if (!count) delete this;
        return count;
    }

    HRESULT STDMETHODCALLTYPE Show(HWND owner) noexcept override {
        if (!native_) return E_UNEXPECTED;
        const unsigned long long started = GetTickCount64();
        const std::wstring exe = dialog_auto::CurrentProcessExeName();
        const auto policy = dialog_auto::LoadPolicy();
        const auto request_id = MakeRequestId();
        const std::wstring request_hex = RequestHex(request_id);
        const bool enabled = dialog_auto::IsEnabledForPath(ModulePath());
        const bool blocked = dialog_auto::IsBlocked(policy, exe);
        const wchar_t* verbose = policy.Verbose()
            ? (hard_native_ ? L"hard-native" : soft_native_ ? L"soft-native" : L"picker")
            : nullptr;
        if (!enabled || hard_native_ || blocked || (soft_native_ && !policy.compat)) {
            const wchar_t* reason = !enabled ? L"disabled" : blocked ? L"blocked"
                                   : hard_native_ ? L"contract" : L"compat";
            LogDialogShow(L"native", reason, 0, request_hex.c_str(), exe.c_str(),
                          GetTickCount64() - started, verbose);
            return native_->Show(owner);
        }

        const auto request = BuildRequest();
        const int operation = static_cast<int>(request.operation);

        HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE cancel = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!done || !cancel) {
            if (done) CloseHandle(done);
            if (cancel) CloseHandle(cancel);
            return native_->Show(owner);
        }
        ipc::picker::PickerClientOutcome outcome;
        std::thread worker([&] {
            try {
                outcome = ipc::picker::RunPickerClientDetailed(
                    ExecutablePath(), ipc::picker::Message{request_id, request}, owner,
                    cancel);
            } catch (...) {
            }
            SetEvent(done);
        });
        bool quit = false;
        for (;;) {
            HANDLE handles[2]{done, cancel};
            const DWORD wait = MsgWaitForMultipleObjectsEx(2, handles, 100, QS_ALLINPUT,
                                                           MWMO_INPUTAVAILABLE);
            if (wait == WAIT_OBJECT_0) break;
            if (wait == WAIT_FAILED) {
                SetEvent(cancel);
                break;
            }
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                if (message.message == WM_QUIT) {
                    PostQuitMessage(static_cast<int>(message.wParam));
                    quit = true;
                    SetEvent(cancel);
                } else {
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
            }
        }
        worker.join();
        CloseHandle(done);
        CloseHandle(cancel);
        if (quit) return HRESULT_FROM_WIN32(ERROR_CANCELLED);

        const auto* response = std::get_if<ipc::picker::Response>(&outcome.response.body);
        const wchar_t* failure = L"failed";
        if (response && response->status == ipc::picker::Status::Unsupported)
            failure = L"unsupported";
        else if (response && response->error_source == ipc::picker::ErrorSource::Win32 &&
                 response->error_code == ERROR_TIMEOUT)
            failure = L"timeout";
        if (!response) {
            LogDialogShow(L"native", failure, operation, request_hex.c_str(), exe.c_str(),
                          GetTickCount64() - started);
            return native_->Show(owner);
        }
        if (response->status == ipc::picker::Status::Cancelled) {
            LogDialogShow(L"picker", L"cancelled", operation, request_hex.c_str(), exe.c_str(),
                          GetTickCount64() - started);
            return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        }
        if (response->status != ipc::picker::Status::Accepted || response->paths.empty()) {
            LogDialogShow(L"native", failure, operation, request_hex.c_str(), exe.c_str(),
                          GetTickCount64() - started);
            return native_->Show(owner);
        }

        std::wstring path;
        path.reserve(response->paths.front().size());
        for (const char16_t c : response->paths.front())
            path.push_back(static_cast<wchar_t>(c));
        ComPtr<IShellItem> item;
        if (FAILED(SaveItemFromPath(path, &item)) || !item) {
            LogDialogShow(L"native", L"materialize", operation, request_hex.c_str(), exe.c_str(),
                          GetTickCount64() - started);
            return native_->Show(owner);
        }
        item_ = std::move(item);
        filter_index_ = response->filter_index + 1;
        LogDialogShow(L"picker", L"accepted", operation, request_hex.c_str(), exe.c_str(),
                      GetTickCount64() - started);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetFileTypes(UINT count, const COMDLG_FILTERSPEC* filters) noexcept override {
        filter_labels_.clear();
        filter_patterns_.clear();
        if (count && filters) {
            for (UINT i = 0; i < count; ++i) {
                filter_labels_.emplace_back(filters[i].pszName ? filters[i].pszName : L"");
                filter_patterns_.emplace_back(filters[i].pszSpec ? filters[i].pszSpec : L"");
            }
        }
        return native_->SetFileTypes(count, filters);
    }
    HRESULT STDMETHODCALLTYPE SetFileTypeIndex(UINT index) noexcept override {
        filter_index_ = index;
        return native_->SetFileTypeIndex(index);
    }
    HRESULT STDMETHODCALLTYPE GetFileTypeIndex(UINT* index) noexcept override {
        if (item_) {
            if (!index) return E_POINTER;
            *index = filter_index_;
            return S_OK;
        }
        return native_->GetFileTypeIndex(index);
    }
    HRESULT STDMETHODCALLTYPE Advise(IFileDialogEvents* events, DWORD* cookie) noexcept override {
        hard_native_ = true;
        return native_->Advise(events, cookie);
    }
    HRESULT STDMETHODCALLTYPE Unadvise(DWORD cookie) noexcept override {
        return native_->Unadvise(cookie);
    }
    HRESULT STDMETHODCALLTYPE SetOptions(FILEOPENDIALOGOPTIONS options) noexcept override {
        options_ = options;
        if (options & ~kSaveSupportedOptions) soft_native_ = true;
        return native_->SetOptions(options);
    }
    HRESULT STDMETHODCALLTYPE GetOptions(FILEOPENDIALOGOPTIONS* options) noexcept override {
        return native_->GetOptions(options);
    }
    HRESULT STDMETHODCALLTYPE SetDefaultFolder(IShellItem* folder) noexcept override {
        initial_folder_ = DisplayPath(folder);
        return native_->SetDefaultFolder(folder);
    }
    HRESULT STDMETHODCALLTYPE SetFolder(IShellItem* folder) noexcept override {
        initial_folder_ = DisplayPath(folder);
        return native_->SetFolder(folder);
    }
    HRESULT STDMETHODCALLTYPE GetFolder(IShellItem** folder) noexcept override {
        if (item_ && folder) {
            const std::wstring path = DisplayPath(item_.Get());
            const size_t slash = path.find_last_of(L"\\/");
            if (slash != std::wstring::npos) {
                const std::wstring parent = path.substr(0, slash);
                if (SUCCEEDED(ItemFromPath(parent, folder)) && *folder) return S_OK;
            }
        }
        return native_->GetFolder(folder);
    }
    HRESULT STDMETHODCALLTYPE GetCurrentSelection(IShellItem** item) noexcept override {
        if (item_) {
            if (!item) return E_POINTER;
            return item_.CopyTo(item);
        }
        return native_->GetCurrentSelection(item);
    }
    HRESULT STDMETHODCALLTYPE SetFileName(LPCWSTR name) noexcept override {
        filename_ = name ? name : L"";
        return native_->SetFileName(name);
    }
    HRESULT STDMETHODCALLTYPE GetFileName(LPWSTR* name) noexcept override {
        if (item_ && name) {
            const std::wstring path = DisplayPath(item_.Get());
            const wchar_t* leaf = PathFindFileNameW(path.c_str());
            return SHStrDupW(leaf ? leaf : L"", name);
        }
        return native_->GetFileName(name);
    }
    HRESULT STDMETHODCALLTYPE SetTitle(LPCWSTR title) noexcept override {
        title_ = title ? title : L"";
        return native_->SetTitle(title);
    }
    HRESULT STDMETHODCALLTYPE SetOkButtonLabel(LPCWSTR label) noexcept override {
        soft_native_ = true;
        return native_->SetOkButtonLabel(label);
    }
    HRESULT STDMETHODCALLTYPE SetFileNameLabel(LPCWSTR label) noexcept override {
        soft_native_ = true;
        return native_->SetFileNameLabel(label);
    }
    HRESULT STDMETHODCALLTYPE GetResult(IShellItem** item) noexcept override {
        if (item_) {
            if (!item) return E_POINTER;
            return item_.CopyTo(item);
        }
        return native_->GetResult(item);
    }
    HRESULT STDMETHODCALLTYPE AddPlace(IShellItem* place, FDAP disposition) noexcept override {
        soft_native_ = true;
        return native_->AddPlace(place, disposition);
    }
    HRESULT STDMETHODCALLTYPE SetDefaultExtension(LPCWSTR extension) noexcept override {
        default_extension_ = extension ? extension : L"";
        return native_->SetDefaultExtension(extension);
    }
    HRESULT STDMETHODCALLTYPE Close(HRESULT result) noexcept override {
        return native_->Close(result);
    }
    HRESULT STDMETHODCALLTYPE SetClientGuid(REFGUID guid) noexcept override {
        soft_native_ = true;
        return native_->SetClientGuid(guid);
    }
    HRESULT STDMETHODCALLTYPE ClearClientData() noexcept override {
        soft_native_ = true;
        return native_->ClearClientData();
    }
    HRESULT STDMETHODCALLTYPE SetFilter(IShellItemFilter* filter) noexcept override {
        hard_native_ = true;
        return native_->SetFilter(filter);
    }
    HRESULT STDMETHODCALLTYPE SetSaveAsItem(IShellItem* item) noexcept override {
        const std::wstring path = DisplayPath(item);
        if (!path.empty()) {
            const size_t slash = path.find_last_of(L"\\/");
            if (slash != std::wstring::npos) {
                initial_folder_ = path.substr(0, slash);
                filename_ = path.substr(slash + 1);
            }
        }
        return native_->SetSaveAsItem(item);
    }
    HRESULT STDMETHODCALLTYPE SetProperties(IPropertyStore* store) noexcept override {
        // The picker cannot carry arbitrary property stores; keep the native
        // dialog for this call so the result keeps its metadata semantics.
        hard_native_ = true;
        return native_->SetProperties(store);
    }
    HRESULT STDMETHODCALLTYPE SetCollectedProperties(IPropertyDescriptionList* properties,
                                                     BOOL append_default) noexcept override {
        hard_native_ = true;
        return native_->SetCollectedProperties(properties, append_default);
    }
    HRESULT STDMETHODCALLTYPE GetProperties(IPropertyStore** store) noexcept override {
        return native_->GetProperties(store);
    }
    HRESULT STDMETHODCALLTYPE ApplyProperties(IShellItem* item, IPropertyStore* store, HWND hwnd,
                                              IFileOperationProgressSink* sink) noexcept override {
        return native_->ApplyProperties(item, store, hwnd, sink);
    }

private:
    ipc::picker::Request BuildRequest() const {
        ipc::picker::Request request;
        request.operation = ipc::picker::Operation::SaveFile;
        request.required_capabilities = ipc::picker::Save;
        // Save mode always confirms an existing target, matching the native
        // dialog's default FOS_OVERWRITEPROMPT.
        request.options |= ipc::picker::OverwritePrompt;
        for (size_t i = 0; i < filter_patterns_.size(); ++i) {
            if (filter_patterns_[i].empty()) continue;
            const std::wstring& label =
                filter_labels_[i].empty() ? filter_patterns_[i] : filter_labels_[i];
            request.filters.push_back({ToUtf16(label), ToUtf16(filter_patterns_[i])});
        }
        if (!request.filters.empty()) {
            request.required_capabilities |= ipc::picker::Filters;
            request.filter_index =
                filter_index_ > 0 && filter_index_ <= request.filters.size() ? filter_index_ - 1 : 0;
        }
        if (options_ & FOS_FORCESHOWHIDDEN) request.options |= ipc::picker::ShowHidden;
        request.initial_directory = ToUtf16(initial_folder_);
        request.filename = ToUtf16(filename_);
        request.default_extension = ToUtf16(default_extension_);
        if (!title_.empty()) {
            request.required_capabilities |= ipc::picker::DialogLabels;
            request.label_flags |= ipc::picker::LabelTitle;
            request.title = ToUtf16(title_);
        }
        return request;
    }

    std::atomic<ULONG> references_{1};
    ComPtr<IFileSaveDialog> native_;
    bool hard_native_ = false;
    bool soft_native_ = false;
    FILEOPENDIALOGOPTIONS options_ = 0;
    UINT filter_index_ = 0;
    std::vector<std::wstring> filter_labels_;
    std::vector<std::wstring> filter_patterns_;
    std::wstring initial_folder_;
    std::wstring filename_;
    std::wstring title_;
    std::wstring default_extension_;
    ComPtr<IShellItem> item_;
};

} // namespace

HRESULT CreateDialogProxy(IUnknown* native, REFIID iid, void** output) noexcept {
    if (!native || !output) return E_POINTER;
    *output = nullptr;
    try {
        ComPtr<IFileOpenDialog> dialog;
        if (FAILED(native->QueryInterface(IID_PPV_ARGS(&dialog))) || !dialog)
            return E_NOINTERFACE;
        auto* proxy = new (std::nothrow) DialogProxy(std::move(dialog));
        if (!proxy) return E_OUTOFMEMORY;
        const HRESULT result = proxy->QueryInterface(iid, output);
        proxy->Release();
        return result;
    } catch (...) {
        return E_FAIL;
    }
}

HRESULT CreateSaveDialogProxy(IUnknown* native, REFIID iid, void** output) noexcept {
    if (!native || !output) return E_POINTER;
    *output = nullptr;
    try {
        ComPtr<IFileSaveDialog> dialog;
        if (FAILED(native->QueryInterface(IID_PPV_ARGS(&dialog))) || !dialog)
            return E_NOINTERFACE;
        auto* proxy = new (std::nothrow) SaveDialogProxy(std::move(dialog));
        if (!proxy) return E_OUTOFMEMORY;
        const HRESULT result = proxy->QueryInterface(iid, output);
        proxy->Release();
        return result;
    } catch (...) {
        return E_FAIL;
    }
}

} // namespace luling::dialog_bridge
