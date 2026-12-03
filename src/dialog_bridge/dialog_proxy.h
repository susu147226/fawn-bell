#pragma once

#include <objbase.h>
#include <shobjidl.h>

namespace luling::dialog_bridge {

// Wraps a freshly created native open dialog. On success the proxy owns the
// native reference; on failure `native` is left untouched and *output is null.
HRESULT CreateDialogProxy(IUnknown* native, REFIID iid, void** output) noexcept;

// The save-dialog counterpart. Both proxies drive the same picker pipe; this
// one maps IFileSaveDialog's default extension and overwrite semantics.
HRESULT CreateSaveDialogProxy(IUnknown* native, REFIID iid, void** output) noexcept;

} // namespace luling::dialog_bridge
