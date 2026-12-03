#include "registration.h"

#include <objbase.h>
#include <shlwapi.h>

#include <iterator>
#include <string>

namespace luling::dialog_auto {
namespace {

constexpr wchar_t kConfigKey[] = L"Software\\Luling\\DialogAuto";
constexpr wchar_t kOpenClsidKey[] =
    L"Software\\Classes\\CLSID\\{DC1C5A9C-E88A-4DDE-A5A1-60F82A20AEF7}";
constexpr wchar_t kSaveClsidKey[] =
    L"Software\\Classes\\CLSID\\{C0B4E2F3-BA21-4773-8DBA-335EC946EB8B}";
constexpr wchar_t kOwnerValue[] = L"LulingDialogAutoOwner";
constexpr wchar_t kDllPathValue[] = L"DllPath";
constexpr wchar_t kEnabledValue[] = L"Enabled";
constexpr wchar_t kStageValue[] = L"Stage";

constexpr const wchar_t* kClsidKeys[] = {kOpenClsidKey, kSaveClsidKey};

struct Key {
    HKEY handle = nullptr;
    ~Key() {
        if (handle) RegCloseKey(handle);
    }
    void Reset() {
        if (handle) RegCloseKey(handle);
        handle = nullptr;
    }
};

bool OpenKey(HKEY root, const wchar_t* sub, REGSAM access, Key& key) {
    return RegOpenKeyExW(root, sub, 0, access, &key.handle) == ERROR_SUCCESS;
}

LONG CreateKey(HKEY root, const wchar_t* sub, REGSAM access, Key& key,
               DWORD* disposition = nullptr) {
    DWORD created = 0;
    const LONG result = RegCreateKeyExW(root, sub, 0, nullptr, 0, access,
                                        nullptr, &key.handle, &created);
    if (disposition) *disposition = created;
    return result;
}

bool ReadString(HKEY key, const wchar_t* name, std::wstring& value) {
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS ||
        type != REG_SZ || !bytes)
        return false;
    std::wstring text(bytes / sizeof(wchar_t), L'\0');
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(text.data()),
                         &bytes) != ERROR_SUCCESS)
        return false;
    text.resize(bytes / sizeof(wchar_t));
    while (!text.empty() && text.back() == L'\0') text.pop_back();
    value = std::move(text);
    return true;
}

bool ReadDword(HKEY key, const wchar_t* name, DWORD& value) {
    DWORD type = 0;
    DWORD bytes = sizeof(value);
    return RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(&value),
                            &bytes) == ERROR_SUCCESS &&
           type == REG_DWORD;
}

bool WriteString(HKEY key, const wchar_t* name, const std::wstring& value) {
    return RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                          static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))) ==
           ERROR_SUCCESS;
}

bool WriteDword(HKEY key, const wchar_t* name, DWORD value) {
    return RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value),
                          sizeof(value)) == ERROR_SUCCESS;
}

std::wstring NativeComdlgPath() {
    wchar_t directory[MAX_PATH]{};
    const UINT length = GetSystemDirectoryW(directory, MAX_PATH);
    if (!length || length >= MAX_PATH) return {};
    return std::wstring(directory, length) + L"\\comdlg32.dll";
}

bool ValidDllPath(const std::wstring& path, std::wstring& full_path, std::wstring& error) {
    if (path.empty()) {
        error = L"empty path";
        return false;
    }
    wchar_t full[32768]{};
    if (!GetFullPathNameW(path.c_str(), static_cast<DWORD>(std::size(full)), full, nullptr)) {
        error = L"invalid path";
        return false;
    }
    if (PathIsRelativeW(full) || PathIsUNC(full)) {
        error = L"local absolute path required";
        return false;
    }
    const wchar_t* name = PathFindFileNameW(full);
    if (_wcsicmp(name, kDllName) != 0) {
        error = L"unexpected dll name";
        return false;
    }
    wchar_t root[4]{full[0], L':', L'\\', L'\0'};
    if (GetDriveTypeW(root) != DRIVE_FIXED) {
        error = L"fixed drive required";
        return false;
    }
    const DWORD attributes = GetFileAttributesW(full);
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        error = L"dll missing";
        return false;
    }
    full_path = full;
    return true;
}

// A user CLSID override that survives a failed delete must still activate the
// native dialog. Writing comdlg32 first means the worst case is "no takeover",
// never "file dialogs no longer open".
bool WriteNativeRegistration(HKEY key) {
    const std::wstring native = NativeComdlgPath();
    if (native.empty()) return false;
    if (!WriteString(key, kOwnerValue, kOwner)) return false;
    Key inproc;
    if (CreateKey(key, L"InprocServer32", KEY_READ | KEY_WRITE, inproc) != ERROR_SUCCESS)
        return false;
    return WriteString(inproc.handle, nullptr, native) &&
           WriteString(inproc.handle, L"ThreadingModel", L"Apartment");
}

bool CleanupClsid(const wchar_t* key_path, std::wstring& error) {
    Key clsid;
    const LONG opened = RegOpenKeyExW(HKEY_CURRENT_USER, key_path, 0, KEY_ALL_ACCESS,
                                      &clsid.handle);
    if (opened == ERROR_FILE_NOT_FOUND || opened == ERROR_PATH_NOT_FOUND) return true;
    if (opened != ERROR_SUCCESS) {
        error = L"cannot open the dialog registration";
        return false;
    }
    std::wstring owner;
    if (!ReadString(clsid.handle, kOwnerValue, owner) || owner != kOwner) {
        // Never touch another product's per-user registration.
        return true;
    }
    clsid.Reset();

    RegDeleteTreeW(HKEY_CURRENT_USER, key_path);
    const LONG deleted = RegDeleteKeyW(HKEY_CURRENT_USER, key_path);
    if (deleted == ERROR_SUCCESS || deleted == ERROR_FILE_NOT_FOUND ||
        deleted == ERROR_PATH_NOT_FOUND)
        return true;

    // The delete was blocked (a loaded DLL or an ACL). Leave a native
    // registration behind so open/save dialogs keep working without takeover.
    Key remaining;
    if (CreateKey(HKEY_CURRENT_USER, key_path, KEY_READ | KEY_WRITE, remaining) == ERROR_SUCCESS &&
        WriteNativeRegistration(remaining.handle))
        return true;
    error = L"cannot restore the system dialog registration";
    return false;
}

bool EnableClsid(const wchar_t* key_path, const std::wstring& dll_path,
                 std::wstring& error) {
    Key clsid;
    DWORD disposition = 0;
    const LONG created = CreateKey(HKEY_CURRENT_USER, key_path, KEY_READ | KEY_WRITE, clsid,
                                   &disposition);
    if (created != ERROR_SUCCESS) {
        error = L"cannot write the dialog registration";
        return false;
    }
    if (disposition == REG_OPENED_EXISTING_KEY) {
        std::wstring owner;
        if (ReadString(clsid.handle, kOwnerValue, owner)) {
            if (owner != kOwner) {
                error = L"another product owns the dialog registration";
                return false;
            }
        } else {
            // A partially cleaned key with no server is ours to reclaim;
            // anything with an InprocServer32 is someone else's.
            Key server;
            if (OpenKey(clsid.handle, L"InprocServer32", KEY_READ, server)) {
                error = L"another product owns the dialog registration";
                return false;
            }
        }
    }
    if (!WriteString(clsid.handle, kOwnerValue, kOwner)) {
        error = L"cannot claim the dialog registration";
        return false;
    }
    Key inproc;
    if (CreateKey(clsid.handle, L"InprocServer32", KEY_READ | KEY_WRITE, inproc) !=
        ERROR_SUCCESS) {
        error = L"cannot write the dialog server";
        return false;
    }
    if (!WriteString(inproc.handle, nullptr, dll_path) ||
        !WriteString(inproc.handle, L"ThreadingModel", L"Apartment")) {
        error = L"cannot write the dialog server";
        return false;
    }
    return true;
}

} // namespace

State Inspect() {
    State state;
    Key config;
    if (!OpenKey(HKEY_CURRENT_USER, kConfigKey, KEY_READ, config))
        return state;
    DWORD enabled = 0;
    ReadDword(config.handle, kEnabledValue, enabled);
    ReadString(config.handle, kDllPathValue, state.dll_path);
    if (!enabled) return state;

    for (const wchar_t* key_path : kClsidKeys) {
        Key clsid;
        if (!OpenKey(HKEY_CURRENT_USER, key_path, KEY_READ, clsid)) {
            state.status = Status::PathMismatch;
            state.detail = key_path == kSaveClsidKey ? L"save registration missing"
                                                     : L"open registration missing";
            return state;
        }
        std::wstring owner;
        if (!ReadString(clsid.handle, kOwnerValue, owner) || owner != kOwner) {
            state.status = Status::Conflict;
            state.detail = key_path == kSaveClsidKey ? L"foreign save registration"
                                                     : L"foreign open registration";
            return state;
        }
        Key inproc;
        std::wstring registered;
        std::wstring threading;
        if (!OpenKey(clsid.handle, L"InprocServer32", KEY_READ, inproc) ||
            !ReadString(inproc.handle, nullptr, registered) ||
            !ReadString(inproc.handle, L"ThreadingModel", threading) ||
            _wcsicmp(threading.c_str(), L"Apartment") != 0) {
            state.status = Status::PathMismatch;
            state.detail = L"registration shape";
            return state;
        }
        if (_wcsicmp(registered.c_str(), state.dll_path.c_str()) != 0) {
            state.status = Status::PathMismatch;
            state.detail = L"registered path differs";
            state.dll_path = registered;
            return state;
        }
        const DWORD attributes = GetFileAttributesW(registered.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            state.status = Status::MissingDll;
            return state;
        }
    }
    state.status = Status::Enabled;
    return state;
}

bool Enable(const std::wstring& dll_path, std::wstring& error) {
    std::wstring full;
    if (!ValidDllPath(dll_path, full, error)) return false;

    Key config;
    const LONG config_result = CreateKey(HKEY_CURRENT_USER, kConfigKey, KEY_READ | KEY_WRITE, config);
    if (config_result != ERROR_SUCCESS) {
        error = L"cannot open configuration " + std::to_wstring(config_result);
        return false;
    }
    DWORD stage = 0;
    if (ReadDword(config.handle, kStageValue, stage) && stage) Disable(error);

    for (const wchar_t* key_path : kClsidKeys) {
        Key probe;
        if (!OpenKey(HKEY_CURRENT_USER, key_path, KEY_READ, probe)) continue;
        std::wstring owner;
        if (!ReadString(probe.handle, kOwnerValue, owner) || owner != kOwner) {
            error = L"another product owns the open or save dialog registration";
            return false;
        }
    }

    DWORD enabled = 0;
    std::wstring current;
    ReadDword(config.handle, kEnabledValue, enabled);
    ReadString(config.handle, kDllPathValue, current);
    if (enabled && _wcsicmp(current.c_str(), full.c_str()) == 0 &&
        Inspect().status == Status::Enabled)
        return true;

    if (!WriteDword(config.handle, kEnabledValue, 0) ||
        !WriteString(config.handle, kDllPathValue, full) ||
        !WriteDword(config.handle, kStageValue, 1)) {
        error = L"cannot write journal";
        return false;
    }
    RegFlushKey(config.handle);

    bool ok = true;
    for (const wchar_t* key_path : kClsidKeys) {
        if (!ok) break;
        ok = EnableClsid(key_path, full, error);
    }
    if (!ok) {
        WriteDword(config.handle, kEnabledValue, 0);
        for (const wchar_t* key_path : kClsidKeys) {
            std::wstring ignored;
            CleanupClsid(key_path, ignored);
        }
        WriteDword(config.handle, kStageValue, 0);
        error = L"registration failed";
        return false;
    }
    if (!WriteDword(config.handle, kEnabledValue, 1) ||
        !WriteDword(config.handle, kStageValue, 0)) {
        error = L"cannot commit configuration";
        return false;
    }
    RegFlushKey(config.handle);
    return true;
}

bool Disable(std::wstring& error) {
    Key config;
    if (OpenKey(HKEY_CURRENT_USER, kConfigKey, KEY_ALL_ACCESS, config))
        WriteDword(config.handle, kEnabledValue, 0);
    bool ok = true;
    for (const wchar_t* key_path : kClsidKeys) {
        std::wstring failure;
        if (!CleanupClsid(key_path, failure)) {
            ok = false;
            if (error.empty()) error = failure;
        }
    }
    if (config.handle) {
        WriteDword(config.handle, kStageValue, 0);
        RegFlushKey(config.handle);
    }
    return ok;
}

bool IsEnabledForPath(const std::wstring& module_path) {
    Key config;
    if (!OpenKey(HKEY_CURRENT_USER, kConfigKey, KEY_READ, config)) return false;
    DWORD enabled = 0;
    std::wstring dll_path;
    if (!ReadDword(config.handle, kEnabledValue, enabled) || !enabled) return false;
    if (!ReadString(config.handle, kDllPathValue, dll_path)) return false;
    return _wcsicmp(dll_path.c_str(), module_path.c_str()) == 0;
}

} // namespace luling::dialog_auto
