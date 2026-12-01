#include "window_overview_ui.h"

#include "app_internal.h"
#include "app_navigation.h"
#include "app_runtime.h"
#include "reopen_closed.h"
#include "window_factory.h"
#include "window_identity.h"
#include "window_identity_ui.h"
#include "window_merge.h"
#include "window_overview.h"
#include "../common/localization.h"
#include "../common/path_utils.h"
#include "../fs/fs_enum.h"
#include "../ui/ui_renderer.h"

#include <windowsx.h>

#include <algorithm>
#include <cwchar>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace luling::app {
namespace {

constexpr size_t kCardChips = 10;  // more tabs: "还有 N 个标签页", which goes to the window

std::vector<HWND> OpenWindows(const AppState& s) {
    std::vector<HWND> out;
    s.core.windows.ForEach([&](HWND hwnd, AppState&) { out.push_back(hwnd); });
    return out;
}

std::wstring FormatCount(l10n::StringId id, int n) {
    wchar_t buf[160]{};
    swprintf_s(buf, l10n::Get(id).c_str(), n);
    return buf;
}

std::wstring FolderOf(const LayoutTab& tab) {
    const Tab* view = tab.ActiveFolder();
    if (!view) return {};
    const std::wstring& path = view->current_path;
    return fs::IsVirtualPath(path) ? TabTitle(path) : path::StripExtendedPathPrefix(path);
}

ui::WindowOverviewCard CardFor(const AppState& s, AppState& w) {
    ui::WindowOverviewCard card;
    card.name = WindowDisplayName(w);
    card.rgb = ValidWindowColor(w.window_identity.color) ? kWindowColors[w.window_identity.color] : 0x94A3B8;
    card.current = &w == &s;
    const size_t count = w.window_tabs.items.size();
    card.meta = count == 1 ? l10n::Get(l10n::StringId::WindowSwitcherTabOne)
                           : FormatCount(l10n::StringId::WindowSwitcherTabs, static_cast<int>(count));
    if (w.hwnd && IsIconic(w.hwnd))
        card.meta += L" · " + l10n::Get(l10n::StringId::WindowOverviewMinimized);
    for (size_t i = 0; i < count && card.chips.size() < kCardChips; ++i) {
        const auto& tab = w.window_tabs.items[i];
        if (!tab) continue;
        ui::WindowOverviewChip chip;
        chip.title = LayoutTabTitle(*tab);
        chip.path = FolderOf(*tab);
        chip.tab = i;
        chip.active = i == w.window_tabs.active;
        card.chips.push_back(std::move(chip));
    }
    if (count > card.chips.size())
        card.more = FormatCount(l10n::StringId::WindowOverviewMore, static_cast<int>(count - card.chips.size()));
    return card;
}

void Kick(AppState& s) {
    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}

// Cards again from the live windows; their places stay (SyncOverviewOrder).
void Refresh(AppState& s) {
    auto& view = s.renderer.WindowOverview();
    if (!s.window_overview.open) {
        view.Hide();
        Kick(s);
        return;
    }
    SyncOverviewOrder(s.window_overview.order, OpenWindows(s));
    ui::WindowOverviewData data;
    data.title = l10n::Get(l10n::StringId::WindowOverviewTitle);
    data.hint = l10n::Get(l10n::StringId::WindowOverviewHint);
    data.notice = s.window_overview.notice;
    data.merge_all = l10n::Get(l10n::StringId::WindowOverviewMergeAll);
    data.done = l10n::Get(l10n::StringId::WindowOverviewDone);
    data.switch_to = l10n::Get(l10n::StringId::WindowOverviewSwitch);
    data.current = l10n::Get(l10n::StringId::WindowOverviewCurrent);
    data.new_window = l10n::Get(l10n::StringId::WindowOverviewNewWindow);
    data.can_merge_all = s.window_overview.order.size() > 1;
    for (HWND hwnd : s.window_overview.order) {
        AppState* w = s.core.windows.Lookup(hwnd);
        data.cards.push_back(w ? CardFor(s, *w) : ui::WindowOverviewCard{});
    }
    RECT client{};
    GetClientRect(s.hwnd, &client);
    view.Show(std::move(data),
              D2D1::RectF(0.0f, 0.0f, static_cast<float>(client.right), static_cast<float>(client.bottom)),
              s.scale);
    Kick(s);
}

void EndPress(AppState& s) {
    const bool had_capture = s.window_overview.pressed && GetCapture() == s.hwnd;
    s.window_overview.pressed = false;
    s.window_overview.dragging = false;
    s.window_overview.press_card = -1;
    s.renderer.WindowOverview().EndDrag();
    if (had_capture) ReleaseCapture();
}

void Close(AppState& s) {
    EndPress(s);
    s.window_overview.open = false;
    s.window_overview.order.clear();
    s.window_overview.notice.clear();
    s.renderer.WindowOverview().Hide();
    Kick(s);
}

AppState* WindowOfCard(AppState& s, int card) {
    if (card < 0 || static_cast<size_t>(card) >= s.window_overview.order.size()) return nullptr;
    return s.core.windows.Lookup(s.window_overview.order[static_cast<size_t>(card)]);
}

// Goes to a window (and one of its tabs); the overview closes.
void GoTo(AppState& s, int card, std::optional<size_t> tab) {
    AppState* w = WindowOfCard(s, card);
    Close(s);
    if (!w) return;
    if (tab && *tab < w->window_tabs.items.size() && *tab != w->window_tabs.active) SwitchTab(*w, *tab);
    if (w != &s) RevealWindow(*w);  // restores a minimized or hidden window
}

// Moves a tab from one window to another (at the end), rebinding both.
bool MoveTabToWindow(AppState& src, size_t tab, AppState& dst, size_t insert_at, bool allow_last) {
    RememberLayoutFocus(src);
    std::unique_ptr<LayoutTab> moved = src.window_tabs.TakeTab(tab, allow_last);
    if (!moved) return false;
    BindCurrentLayout(src);
    dst.window_tabs.InsertTab(std::move(moved), insert_at);
    BindCurrentLayout(dst);
    RevalidateVisibleFolders(src);
    RevalidateVisibleFolders(dst);
    InvalidateRect(src.hwnd, nullptr, FALSE);
    if (dst.hwnd != src.hwnd) InvalidateRect(dst.hwnd, nullptr, FALSE);
    return true;
}

void MergeAll(AppState& s) {
    std::vector<HWND> others;
    for (HWND hwnd : s.window_overview.order)
        if (hwnd != s.hwnd) others.push_back(hwnd);
    Close(s);
    MergeWindowsInto(s);  // one toast here undoes all of them
}

// Windows open and go away below: activation changes must not close the
// overview meanwhile, and it takes the foreground back afterwards.
template <class F> void Busy(AppState& s, F&& f) {
    s.window_overview.busy = true;
    f();
    s.window_overview.busy = false;
    if (IsWindow(s.hwnd) && GetForegroundWindow() != s.hwnd) SetForegroundWindow(s.hwnd);
}

// A dragged tab released over `over`. Returns false when `s` went away.
bool Drop(AppState& s, const ui::OverviewHit& over) {
    const int source_card = s.window_overview.press_card;
    const size_t tab = s.window_overview.press_tab;
    AppState* src = WindowOfCard(s, source_card);
    if (!src || tab >= src->window_tabs.items.size()) return true;
    const bool on_card = over.kind == ui::OverviewHitKind::Card || over.kind == ui::OverviewHitKind::Chip ||
                         over.kind == ui::OverviewHitKind::Switch || over.kind == ui::OverviewHitKind::More;
    const OverviewDrop drop = DecideOverviewDrop(source_card, src->window_tabs.items.size(),
                                                 on_card ? over.card : -1,
                                                 over.kind == ui::OverviewHitKind::NewWindow);
    AppState* dst = on_card ? WindowOfCard(s, over.card) : nullptr;
    switch (drop) {
    case OverviewDrop::None:
        break;
    case OverviewDrop::AlreadyAlone:
        s.window_overview.notice = l10n::Get(l10n::StringId::WindowOverviewAlone);
        break;
    case OverviewDrop::MoveTab:
        if (dst) MoveTabToWindow(*src, tab, *dst, dst->window_tabs.items.size(), false);
        break;
    case OverviewDrop::MoveLastTab:
        if (!dst) break;
        if (src == &s) {
            // This window's last tab: this window merges into that one, as
            // when it is dragged onto its tab strip (undo toast there).
            WINDOWPLACEMENT before{sizeof(before)};
            GetWindowPlacement(s.hwnd, &before);
            Close(s);
            return !MergeWindowInto(s, *dst, dst->window_tabs.items.size(), before);
        }
        Busy(s, [&] {
            const HWND gone = src->hwnd;
            ShowWindow(gone, SW_HIDE);  // it must not paint without a tab
            if (MoveTabToWindow(*src, tab, *dst, dst->window_tabs.items.size(), true))
                DestroyWindow(gone);
            else
                ShowWindow(gone, SW_SHOWNOACTIVATE);
        });
        break;
    case OverviewDrop::NewWindow:
        Busy(s, [&] {
            WindowInit init;
            init.path = FolderOf(*src->window_tabs.items[tab]);  // only if the tab cannot move
            init.adopt_from = src;
            init.adopt_index = tab;
            OpenLulingWindow(*src, init);
        });
        break;
    }
    return true;
}

void Hover(AppState& s, float x, float y) {
    if (s.renderer.WindowOverview().SetHover(s.renderer.WindowOverview().HitTest(x, y))) Kick(s);
}

bool Down(int vk) { return (GetKeyState(vk) & 0x8000) != 0; }

bool IsToggleKey(WPARAM vk) { return vk == 'O' && Down(VK_CONTROL) && Down(VK_SHIFT) && !Down(VK_MENU); }

void Open(AppState& s) {
    s.window_overview = {};
    s.window_overview.open = true;
    s.window_overview.order = OpenWindows(s);  // most recent first: this window's card leads
    Refresh(s);
}

}  // namespace

bool MergeAllWindows(AppState& s) {
    std::vector<HWND> others;
    for (HWND hwnd : OpenWindows(s))
        if (hwnd != s.hwnd) others.push_back(hwnd);
    if (s.window_overview.open) Close(s);
    if (others.empty()) return false;
    return MergeWindowsInto(s) > 0;  // one toast here undoes all of them
}

void ToggleWindowOverview(AppState& s) {
    if (s.window_overview.open)
        Close(s);
    else
        Open(s);
}

bool WindowOverviewMessage(AppState& s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT& result) {
    if (hwnd != s.hwnd) return false;
    result = 0;
    if (!s.window_overview.open) {
        if (msg == WM_KEYDOWN && IsToggleKey(wParam) && !s.window_switcher.IsOpen()) {
            Open(s);
            return true;
        }
        return false;
    }
    auto& view = s.renderer.WindowOverview();
    const float x = static_cast<float>(GET_X_LPARAM(lParam));
    const float y = static_cast<float>(GET_Y_LPARAM(lParam));
    switch (msg) {
    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE) {
            if (s.window_overview.dragging) {
                EndPress(s);  // the drag stops, the overview stays
                Kick(s);
            } else {
                Close(s);
            }
        } else if (IsToggleKey(wParam)) {
            Close(s);
        }
        return true;  // nothing else acts behind the panel
    case WM_KEYUP:
    case WM_CHAR:
    case WM_DEADCHAR:
        return true;
    case WM_SYSKEYDOWN:
        Close(s);
        return false;  // Alt+F4 and the system menu still work
    case WM_CANCELMODE:
        EndPress(s);
        return false;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        s.window_overview.notice.clear();
        const ui::OverviewHit hit = view.HitTest(x, y);
        switch (hit.kind) {
        case ui::OverviewHitKind::Caption: {
            // The header drags the window, like the title bar it covers.
            const auto screen = POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            POINT sp = screen;
            ClientToScreen(hwnd, &sp);
            SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(sp.x, sp.y));
            return true;
        }
        case ui::OverviewHitKind::Chip: {
            AppState* w = WindowOfCard(s, hit.card);
            if (!w) break;
            // Which tab: the chip's index into the window's tabs.
            ui::WindowOverviewCard card = CardFor(s, *w);
            if (hit.chip < 0 || static_cast<size_t>(hit.chip) >= card.chips.size()) break;
            s.window_overview.pressed = true;
            s.window_overview.dragging = false;
            s.window_overview.press_card = hit.card;
            s.window_overview.press_tab = card.chips[static_cast<size_t>(hit.chip)].tab;
            s.window_overview.press_pt = POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            s.window_overview.press_chip = hit.chip;
            SetCapture(hwnd);
            break;
        }
        case ui::OverviewHitKind::Switch:
        case ui::OverviewHitKind::More:
            GoTo(s, hit.card, std::nullopt);
            return true;
        case ui::OverviewHitKind::MergeAll:
            MergeAll(s);
            return true;
        case ui::OverviewHitKind::Done:
        case ui::OverviewHitKind::Outside:
            Close(s);
            return true;
        default:
            break;
        }
        Refresh(s);  // the notice went away
        return true;
    }
    case WM_MOUSEMOVE:
        if (s.window_overview.pressed) {
            const POINT now{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (!s.window_overview.dragging &&
                OverviewDragStarted(s.window_overview.press_pt, now,
                                    SIZE{GetSystemMetrics(SM_CXDRAG), GetSystemMetrics(SM_CYDRAG)}))
                s.window_overview.dragging = true;
            if (s.window_overview.dragging) {
                view.SetDrag(s.window_overview.press_card, s.window_overview.press_chip, x, y, view.HitTest(x, y));
                SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
                Kick(s);
            }
            return true;
        }
        Hover(s, x, y);
        return true;
    case WM_LBUTTONUP: {
        if (!s.window_overview.pressed) return true;
        const bool dragging = s.window_overview.dragging;
        const int card = s.window_overview.press_card;
        const size_t tab = s.window_overview.press_tab;
        const ui::OverviewHit over = view.HitTest(x, y);
        if (!dragging) {
            EndPress(s);
            GoTo(s, card, tab);  // a click on a tab goes to it
            return true;
        }
        const bool alive = Drop(s, over);
        if (!alive || !s.window_overview.open) return true;  // `s` merged away, or closed
        EndPress(s);
        Refresh(s);
        Hover(s, x, y);
        return true;
    }
    case WM_CAPTURECHANGED:
        if (s.window_overview.pressed && reinterpret_cast<HWND>(lParam) != hwnd) {
            EndPress(s);
            Kick(s);
        }
        return false;
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
        if (s.window_overview.dragging) {
            EndPress(s);
            Kick(s);
        }
        return true;
    case WM_RBUTTONUP:
    case WM_MBUTTONUP:
    case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDBLCLK:
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
    case WM_MOUSEHWHEEL:
        return true;
    case WM_MOUSEWHEEL:
        if (view.Scroll(-static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / WHEEL_DELTA * 64.0f)) Kick(s);
        return true;
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED) {
            Close(s);
        } else {
            Refresh(s);
        }
        return false;
    case WM_KILLFOCUS:
        if (!s.window_overview.busy) Close(s);
        return false;
    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE && !s.window_overview.busy) Close(s);
        return false;
    default:
        return false;
    }
}

}  // namespace luling::app
