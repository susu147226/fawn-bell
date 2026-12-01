#pragma once

#include "../ipc/picker_protocol.h"
#include "../ui/folder_picker_dialog.h"

#include <string>

namespace luling::app {

// Translates a picker request into the in-app picker spec. Returns false for
// capabilities the local picker cannot represent; the caller answers
// Unsupported instead of showing a different dialog.
bool PickerRequestToSpec(const ipc::picker::Request& request, ui::FolderPickerSpec& spec,
                         std::wstring& reason);

} // namespace luling::app
