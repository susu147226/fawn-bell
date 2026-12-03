#pragma once

#include <objbase.h>
#include <shobjidl.h>

namespace luling::dialog_bridge {

// Answered by the takeover proxy and by nothing native. The app's probe uses
// it to tell "the registered class object is ours" from a silent native
// fallback (for example after another product overwrote the registration).
inline constexpr GUID kMarkerIid = {0x5f0b7c2e, 0x3a41, 0x4f0d,
                                    {0x9a, 0x2b, 0x6c, 0x8d, 0x1e, 0x7f, 0x30, 0x11}};

// Wraps a freshly created native open dialog. On success the proxy owns the
// native reference; on failure `native` is left untouched and *output is null.
HRESULT CreateDialogProxy(IUnknown* native, REFIID iid, void** output) noexcept;

// The save-dialog counterpart. Both proxies drive the same picker pipe; this
// one maps IFileSaveDialog's default extension and overwrite semantics.
HRESULT CreateSaveDialogProxy(IUnknown* native, REFIID iid, void** output) noexcept;

} // namespace luling::dialog_bridge
