#pragma once

#include <windows.h>

#include <string>

namespace luling::dialog_auto {

// Per-user takeover registration for CLSID_FileOpenDialog. The DLL is loaded
// by other applications, so every write is journaled and only touches keys
// that carry our owner token.
constexpr wchar_t kOwner[] = L"Luling.DialogAuto.v1";
constexpr wchar_t kDllName[] = L"LulingDialogAuto64.dll";

enum class Status {
    Disabled,
    Enabled,
    Conflict,     // a foreign CLSID registration already exists
    MissingDll,   // configuration names a DLL that is gone
    PathMismatch, // registration points at another DLL
    Error,
};

struct State {
    Status status = Status::Disabled;
    std::wstring dll_path;
    std::wstring detail;
};

State Inspect();

// Enables the takeover for the current user. `dll_path` must be an absolute
// path to LulingDialogAuto64.dll on a fixed drive.
bool Enable(const std::wstring& dll_path, std::wstring& error);
bool Disable(std::wstring& error);

// Used by the DLL itself: true when this exact module is the enabled one.
bool IsEnabledForPath(const std::wstring& module_path);

} // namespace luling::dialog_auto
