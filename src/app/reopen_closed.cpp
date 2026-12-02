#include "reopen_closed.h"

#include "app_internal.h"
#include "app_messages.h"
#include "app_navigation.h"
#include "app_runtime.h"
#include "closed_tabs.h"
#include "session.h"
#include "window_factory.h"
#include "window_registry.h"
#include "../common/localization.h"

#include <algorithm>
#include <cwchar>
#include <memory>
#include <string>
#include <utility>

namespace luling::app {
namespace {

// The group a reopened tab joins: the same one when it is still there (it is
// shown again), else the group made again.
int GroupFor(WindowTabs& tabs, const GroupSessionSnapshot& saved) {
    for (TabGroup& group : tabs.tab_groups) {
        if (group.id == saved.id && group.name == saved.name && group.color_rgb == saved.color_rgb) {
            group.collapsed = false;
            return group.id;
        }
    }
    int id = saved.id;
    const bool taken = std::any_of(tabs.tab_groups.begin(), tabs.tab_groups.end(),
                                   [id](const TabGroup& group) { return group.id == id; });
    if (taken) id = tabs.next_tab_group_id++;
    else tabs.next_tab_group_id = std::max(tabs.next_tab_group_id, id + 1);
    tabs.tab_groups.push_back({id, saved.name, saved.color_rgb, false});
    return id;
}

// Puts the tabs back into `w`, each at its old place (in ascending order, so
// the places line up again), and shows the last of them.
void RestoreInto(AppState& w, const std::vector<ClosedTab>& batch) {
    RememberLayoutFocus(w);
    WindowTabs& tabs = w.window_tabs;
    AppState* const state = &w;
    const SessionTabLoader load = [state](Tab& tab, const std::wstring& path) {
        WarmupUnc(*state, path);
        StartLoadingPath(*state, tab, path, PathLoadReason::RestoreSession);
    };
    const LayoutTab* shown = nullptr;
    for (const ClosedTab& closed : batch) {
        auto tab = std::make_unique<LayoutTab>();
        RestoreLayoutTab(*tab, closed.tab, load);
        RebuildLayoutRoot(*tab);
        if (tab->root && !closed.tab.split_ratios.empty()) ApplySplitRatios(*tab->root, closed.tab.split_ratios);
        LayoutTab* raw = tab.get();
        tabs.InsertTab(std::move(tab), closed.index);  // clears its group
        if (closed.group.id > 0) raw->tab_group = GroupFor(tabs, closed.group);
        shown = raw;
    }
    NormalizeGroupRuns(tabs);
    for (size_t i = 0; i < tabs.items.size(); ++i)
        if (tabs.items[i].get() == shown) tabs.active = i;
    BindCurrentLayout(w);
    InvalidateRect(w.hwnd, nullptr, FALSE);
}

}  // namespace

// Brings a window hidden to the tray back the way the tray icon does.
void RevealWindow(AppState& target) {
    if (target.hidden_to_tray) {
        target.hidden_to_tray = false;
        if (IsIconic(target.hwnd)) ShowWindow(target.hwnd, SW_RESTORE);
        else ShowWindow(target.hwnd, SW_SHOW);
    } else if (IsIconic(target.hwnd)) {
        ShowWindow(target.hwnd, SW_RESTORE);
    }
    SetForegroundWindow(target.hwnd);
}

void RememberClosingTabs(AppState& s, const std::vector<size_t>& indices) {
    const WindowTabs& tabs = s.window_tabs;
    std::vector<size_t> order = indices;
    std::sort(order.begin(), order.end(), std::greater<size_t>());
    order.erase(std::unique(order.begin(), order.end()), order.end());
    // As WindowTabs::CloseTab does from the highest index down: pinned tabs
    // stay, and so does the last tab.
    const uint64_t seq = s.core.close_seq + 1;
    std::vector<ClosedTab> batch;
    size_t remaining = tabs.items.size();
    for (size_t index : order) {
        if (remaining <= 1) break;
        if (index >= tabs.items.size() || !tabs.items[index] || tabs.items[index]->pinned) continue;
        --remaining;
        const LayoutTab& layout = *tabs.items[index];
        if (IsSettingsTab(layout.ActiveFolder())) continue;  // Settings opens from its button
        ClosedTab closed;
        closed.tab = CaptureLayoutTab(layout);
        closed.index = index;
        closed.window = s.hwnd;
        closed.seq = seq;
        for (const TabGroup& group : tabs.tab_groups)
            if (group.id == layout.tab_group) closed.group = {group.id, group.name, group.color_rgb, group.collapsed};
        batch.push_back(std::move(closed));
    }
    if (batch.empty()) return;
    // An earlier "N tabs closed" toast would now bring these back instead.
    DismissReopenToasts(s, WM_REOPEN_CLOSED_TABS);
    std::reverse(batch.begin(), batch.end());  // old order: they go back lowest place first
    s.core.close_seq = seq;
    const size_t count = batch.size();
    s.core.closed_tabs.Push(std::move(batch));
    if (count < 2 || !s.hwnd) return;
    wchar_t title[96]{};
    swprintf_s(title, l10n::Get(l10n::StringId::ReopenTabsToast).c_str(), static_cast<int>(count));
    s.notification_toast.Show(s.hwnd, title, l10n::Get(l10n::StringId::ReopenAction),
                              true, WM_REOPEN_CLOSED_TABS);
}

void ReopenClosedTabs(AppState& s) {
    std::vector<ClosedTab> batch = s.core.closed_tabs.TakeLatestBatch();
    if (batch.empty()) return;
    DismissReopenToasts(s, WM_REOPEN_CLOSED_TABS);
    AppState* target = batch.front().window ? s.core.windows.Lookup(batch.front().window) : nullptr;
    if (!target) target = &s;
    RestoreInto(*target, batch);
    if (target != &s) RevealWindow(*target);
}

void RememberClosingWindow(AppState& s) {
    if (!s.hwnd || s.window_tabs.items.empty()) return;
    ClosedWindow closed;
    WINDOWPLACEMENT wp{sizeof(wp)};
    if (GetWindowPlacement(s.hwnd, &wp)) {
        closed.rect = wp.rcNormalPosition;
        closed.maximized = wp.showCmd == SW_SHOWMAXIMIZED || IsZoomed(s.hwnd);
    }
    RememberLayoutFocus(s);
    closed.active_layout_tab = static_cast<int>(s.window_tabs.active);
    for (const TabGroup& group : s.window_tabs.tab_groups)
        closed.tab_groups.push_back({group.id, group.name, group.color_rgb, group.collapsed});
    for (const auto& layout : s.window_tabs.items)
        if (layout) closed.layout_tabs.push_back(CaptureLayoutTab(*layout));
    if (s.window_tabs.active < s.window_tabs.items.size() && s.window_tabs.items[s.window_tabs.active])
        closed.name = LayoutTabTitle(*s.window_tabs.items[s.window_tabs.active]);
    closed.layout = CaptureWindowLayout(s);
    closed.identity = s.window_identity;
    closed.closed_seq = ++s.core.close_seq;
    const std::wstring name = closed.name;
    s.core.closed_windows.Push(std::move(closed));
    DismissReopenToasts(s, WM_REOPEN_CLOSED_WINDOW);
    // Offered back from the window that stays.
    AppState* next = s.core.windows.MostRecentExcept(s.hwnd);
    if (!next || !next->hwnd) return;
    wchar_t title[128]{};
    swprintf_s(title, l10n::Get(l10n::StringId::ReopenWindowToast).c_str(), name.c_str());
    next->notification_toast.Show(next->hwnd, title, l10n::Get(l10n::StringId::ReopenAction),
                                  true, WM_REOPEN_CLOSED_WINDOW);
}

void ReopenClosedWindow(AppState& s) {
    std::optional<ClosedWindow> closed = s.core.closed_windows.TakeLatest();
    if (!closed) return;
    DismissReopenToasts(s, WM_REOPEN_CLOSED_WINDOW);
    WindowSessionSnapshot restore;
    restore.window_rect = closed->rect;
    restore.maximized = closed->maximized;
    restore.identity = closed->identity;
    if (closed->layout) restore.layout = *closed->layout;
    restore.layout_tabs = std::move(closed->layout_tabs);
    restore.tab_groups = std::move(closed->tab_groups);
    restore.active_layout_tab = closed->active_layout_tab;
    WindowInit init;
    init.restore = &restore;
    OpenWindowOrTab(s, init);
}

void DismissReopenToasts(AppState& s, unsigned message) {
    ForEachWindowSharingCore(s, [message](AppState& window) {
        if (window.hwnd && window.notification_toast.ActionMessage() == message)
            window.notification_toast.DismissNow(window.hwnd);
    });
}

bool ReopenLastClosed(AppState& s) {
    switch (NextToReopen(s.core.closed_tabs, s.core.closed_windows)) {
    case ReopenKind::Tabs:
        ReopenClosedTabs(s);
        return true;
    case ReopenKind::Window:
        // Posted: the window is not created under the key handler.
        PostMessageW(s.hwnd, WM_REOPEN_CLOSED_WINDOW, 0, 0);
        return true;
    case ReopenKind::Nothing:
        break;
    }
    return false;
}

}  // namespace luling::app
