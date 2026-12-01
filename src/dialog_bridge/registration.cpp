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
constexpr wchar_t kOwnerValue[] = L"LulingDialogAutoOwner";
constexpr wchar_t kDllPathValue[] = L"DllPath";
constexpr wchar_t kEnabledValue[] = L"Enabled";
constexpr wchar_t kStageValue[] = L"Stage";

struct Key {
    HKEY handle = nullptr;
    ~Key() {
        if (handle) RegCloseKey(handle);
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

void CleanupRegistration(const std::wstring& dll_path) {
    {
        Key clsid;
        if (!OpenKey(HKEY_CURRENT_USER, kOpenClsidKey, KEY_ALL_ACCESS, clsid)) return;
        std::wstring owner;
        if (!ReadString(clsid.handle, kOwnerValue, owner) || owner != kOwner) return;
        {
            Key inproc;
            std::wstring registered;
            if (OpenKey(clsid.handle, L"InprocServer32", KEY_READ, inproc) &&
                ReadString(inproc.handle, nullptr, registered) && !registered.empty() &&
                _wcsicmp(registered.c_str(), dll_path.c_str()) != 0)
                return;
        }
        RegDeleteKeyW(clsid.handle, L"InprocServer32");
        RegDeleteValueW(clsid.handle, kOwnerValue);
    }
    RegDeleteKeyW(HKEY_CURRENT_USER, kOpenClsidKey);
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

    Key clsid;
    if (!OpenKey(HKEY_CURRENT_USER, kOpenClsidKey, KEY_READ, clsid)) {
        state.status = Status::PathMismatch;
        state.detail = L"registration missing";
        return state;
    }
    std::wstring owner;
    if (!ReadString(clsid.handle, kOwnerValue, owner) || owner != kOwner) {
        state.status = Status::Conflict;
        state.detail = L"foreign registration";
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

    Key probe;
    if (OpenKey(HKEY_CURRENT_USER, kOpenClsidKey, KEY_READ, probe)) {
        std::wstring owner;
        if (!ReadString(probe.handle, kOwnerValue, owner) || owner != kOwner) {
            error = L"another product owns the open dialog registration";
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

    Key clsid;
    DWORD disposition = 0;
    bool ok = CreateKey(HKEY_CURRENT_USER, kOpenClsidKey, KEY_READ | KEY_WRITE, clsid,
                        &disposition) == ERROR_SUCCESS &&
              disposition == REG_CREATED_NEW_KEY;
    if (ok) ok = WriteString(clsid.handle, kOwnerValue, kOwner);
    Key inproc;
    if (ok) ok = CreateKey(clsid.handle, L"InprocServer32", KEY_READ | KEY_WRITE, inproc) == ERROR_SUCCESS;
    if (ok) ok = WriteString(inproc.handle, nullptr, full);
    if (ok) ok = WriteString(inproc.handle, L"ThreadingModel", L"Apartment");

    if (!ok) {
        clsid.handle = (clsid.handle && RegCloseKey(clsid.handle), clsid.handle);
        CleanupRegistration(full);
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
    std::wstring registered;
    if (OpenKey(HKEY_CURRENT_USER, kConfigKey, KEY_ALL_ACCESS, config)) {
        ReadString(config.handle, kDllPathValue, registered);
        WriteDword(config.handle, kEnabledValue, 0);
        RegFlushKey(config.handle);
    }
    if (registered.empty()) {
        State state = Inspect();
        registered = state.dll_path;
    }
    CleanupRegistration(registered);
    Key probe;
    if (OpenKey(HKEY_CURRENT_USER, kOpenClsidKey, KEY_READ, probe)) {
        error = L"registration still present";
        return false;
    }
    if (config.handle) {
        WriteDword(config.handle, kStageValue, 0);
        RegFlushKey(config.handle);
    }
    return true;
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
