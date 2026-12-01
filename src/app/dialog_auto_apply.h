#pragma once

#include <string>

namespace luling::app {

// The takeover DLL: a versioned DialogBridge\<version>\ directory when the
// installer provides one, otherwise the program directory.
std::wstring DialogAutoDllPath();

// Enables or disables the per-user CLSID registration. Enabling fails when
// the DLL is missing.
bool ApplyDialogTakeover(bool enable, std::wstring& error);

} // namespace luling::app
