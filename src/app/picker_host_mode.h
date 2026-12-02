#pragma once

namespace luling::app {

// Hidden: luling.exe --picker-host <pipe> <parent-pid> [owner-hwnd]
// Serves one picker request for another process. Runs before AppCore/AppState
// and the single-instance endpoint; the caller owns modality.
int RunPickerHostMode(int argc, wchar_t** argv);

} // namespace luling::app
