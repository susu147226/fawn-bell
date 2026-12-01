#pragma once

#include "picker_protocol.h"

#include <windows.h>

#include <string>

namespace luling::ipc::picker {

struct PickerClientOutcome {
    Message response;
    bool request_delivered = false;
    bool ui_shown = false;
};

// Runs one picker request against a freshly started luling.exe --picker-host.
// The caller must not be the UI thread: this blocks until the dialog closes.
// `cancel` (optional) closes the pipe, which cancels the host.
PickerClientOutcome RunPickerClientDetailed(std::wstring executable, Message request, HWND owner,
                                            HANDLE cancel);
Message RunPickerClient(std::wstring executable, Message request, HWND owner, HANDLE cancel);

} // namespace luling::ipc::picker
