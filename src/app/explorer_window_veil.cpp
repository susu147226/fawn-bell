// explorer_window_veil.cpp — see explorer_window_veil.h.
#include "explorer_window_veil.h"

#include <dwmapi.h>
#include <cwchar>

namespace luling::app {
namespace {

constexpr wchar_t kVeilProperty[] = L"Luling.ExplorerVeil";
const HANDLE kVeiledWithoutLayer = reinterpret_cast<HANDLE>(1);

bool IsCabinet(HWND hwnd) {
    wchar_t name[32]{};
    return GetClassNameW(hwnd, name, ARRAYSIZE(name)) && wcscmp(name, L"CabinetWClass") == 0;
}

}  // namespace

bool IsExplorerWindowVeiled(HWND hwnd) noexcept {
    return hwnd && GetPropW(hwnd, kVeilProperty) == kVeiledWithoutLayer;
}

bool VeilExplorerWindow(HWND hwnd) noexcept {
    if (!hwnd || !IsCabinet(hwnd) || GetPropW(hwnd, kVeilProperty)) return false;
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    // A window that is already layered owns its transparency; leave it alone.
    if (!style || (style & WS_EX_LAYERED)) return false;
    // Mark first: a crash after this point is recoverable by the marker.
    if (!SetPropW(hwnd, kVeilProperty, kVeiledWithoutLayer)) return false;
    // Cloak through DWM first: it hides the window without waiting for the
    // Explorer UI thread, which is still busy creating the frame.
    const BOOL cloak = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &cloak, sizeof(cloak));
    // SetWindowLongPtr returns the previous (non-zero) style on success.
    const bool layered = SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style | WS_EX_LAYERED) != 0 &&
                         SetLayeredWindowAttributes(hwnd, 0, 0, LWA_ALPHA);
    if (!layered) {
        UnveilExplorerWindow(hwnd);
        return false;
    }
    return true;
}

void UnveilExplorerWindow(HWND hwnd) noexcept {
    if (!IsExplorerWindowVeiled(hwnd)) return;
    // Uncloak while the window is still fully transparent, then restore the
    // style, so the first composited frame is already at full opacity.
    const BOOL cloak = FALSE;
    DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &cloak, sizeof(cloak));
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (style & WS_EX_LAYERED) {
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style & ~WS_EX_LAYERED);
        RedrawWindow(hwnd, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
    }
    RemovePropW(hwnd, kVeilProperty);
}

void UnveilAbandonedExplorerWindows() noexcept {
    EnumWindows([](HWND hwnd, LPARAM) -> BOOL {
        if (IsExplorerWindowVeiled(hwnd) && IsCabinet(hwnd)) UnveilExplorerWindow(hwnd);
        return TRUE;
    }, 0);
}

}  // namespace luling::app
