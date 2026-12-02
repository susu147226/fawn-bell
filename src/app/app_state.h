// app_state.h — Window process state, shot request, and WM_APP message ids.
#pragma once
#include "ai_assistant.h"
#include  "tray_compare_metadata.h"
#include "../common/path_utils.h"

#include "../ui/ui_compositor.h"
#include "../ui/notification_toast.h"
#include "../ui/ui_renderer.h"
#include "../ui/fluent_menu.h"
#include "../ui/drag_drop.h"
#include "../ui/file_operation_dialog.h"
#include "../ui/quick_preview_window.h"
#include "app_core.h"
#include "app_messages.h"
#include "list_type_ahead.h"
#include "preview_selection_follow.h"
#include "../ui/text_diff_window.h"
#include "../ui/bloom_accent_picker.h"
#include "../fs/fs_enum.h"
#include "../fs/fs_recycle.h"
#include "../fs/fs_snapshot.h"
#include "../fs/fs_watch.h"
#include "app_model.h"
#include "live_network_search.h"
#include "tray_compare_metadata.h"
#include "frame_pump.h"
#include <deque>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include "content_results_ui.h"
#include "app_worker.h"
#include "places.h"
#include "app_network_locations.h"
#include "details_meta.h"
#include "folder_sizes.h"
#include "context_menu_prefs.h"
#include "context_menu_controller.h"
#include "shell_verbs.h"
#include "app_prefs.h"
#include "explorer_window_takeover.h"
#include "shell_window_registry.h"
#include "saved_search.h"
#include "search_history.h"
#include "location_history.h"
#include "settings_controller.h"
#include "sidebar_scrollbar_fade.h"
#include "single_instance_coordinator.h"
#include "tray_controller.h"
#include "global_search_hotkey.h"
#include "global_search_window.h"
#include "tab_controller.h"
#include "update_checker.h"
#include "update_installer.h"
#include "session.h"
#include "window_identity.h"
#include "window_switcher.h"
#include "window_overview.h"
#include "duplicate_scan.h"
#include "../index/index_client.h"
#include "app_change_tracking.h"
#include "unc_probe_scheduler.h"
#include "../index/network_agent_client.h"
#include "../index/content_search_client.h"
#include "../ops/ops_manager.h"
#include <windows.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace luling {

constexpr UINT kTimerUi = 1;
// 语音输入: microphone levels and the recognition queue while listening.
constexpr UINT kTimerVoice = 2;

enum class OmnibarMode { Path, Mixed, Command, Project };

struct TrayDeckEntry {
    int batch = -1;
    int sub = -1;
    const app::TrayItem* item = nullptr;
};

struct TagAdsDiscovery {
    std::wstring path;
    std::vector<app::TagAdsRecord> records;
    std::vector<std::wstring> legacy_names;
};

struct ShotRequest {
    bool active = false;
    std::wstring path;
    std::wstring output;
    bool force_dark = false;
    int width = 0;
    int height = 0;
    ui::ViewMode view_mode = ui::ViewMode::Details;
    bool wall = false; // --shot: render the icon grid as a photo wall
    std::wstring language;
    bool update_available = false;
    std::wstring update_state;
    std::chrono::steady_clock::time_point start;
};

struct Timing {
    double first_frame_ms = 0.0;
    double sort_done_ms = 0.0;
    double enum_ms = 0.0;
    double sort_ms = 0.0;
    // Frame breakdown used by the performance overlay.  Draw includes the
    // UI model build and D2D EndDraw; present includes swap-chain pacing.
    double draw_ms = 0.0;
    double present_ms = 0.0;
    bool first_frame_recorded = false;
};

// Byte-by-byte comparison of the two staged files, run on a worker thread.
struct TrayCompareJob {
    std::wstring a, b;
    std::atomic<int> state{1}; // 1 running, 2 identical, 3 different, 4 unreadable
};

// Text-or-binary probe (first 8 KB of both files) for the tray compare "view diff" link.
struct TrayTextProbe {
    std::wstring a, b;
    std::atomic<int> state{0}; // 0 running, 1 both text, 2 binary / unreadable
};

struct SidebarRefreshLoad;
struct AppState {
    explicit AppState(AppCore& shared) : core(shared) {}
    AppCore& core;
    HWND hwnd = nullptr;
    ui::Compositor compositor;
    ui::NotificationToast notification_toast;
    ui::MainRenderer renderer;
    // Vsync-paced frames while highlight glides / list shifts run (frame_pump.h).
    app::FramePump framePump;
    ui::QuickPreviewWindow quickPreview;
    // View row the quick preview was anchored to when Delete ran from inside
    // it; SyncQuickPreview re-anchors there once the listing drops the entry
    // so the preview steps to the neighbouring file instead of closing.
    int quickPreviewAnchorView = -1;
    app::PreviewSelectionFollow quickPreviewSelection;
    // The media pack download the Quick Look codec card now starts by itself
    // fires once per session; after that the card's own button is the retry.
    bool media_pack_auto_started = false;
    // The share the sign-in dialog was already offered for, so a folder that
    // keeps failing does not re-ask on every refresh (B34).
    std::wstring shareCredentialOffered;
    // A device transfer is running on a worker thread; a second drop or paste
    // waits instead of starting a competing MTP session.
    std::atomic<bool> shell_copy_busy{false};
    // A program is being dragged over the toolbar: dropping pins it.
    bool dropToolbarPin = false;
    bool toolbarDropMode = false;
    std::vector<std::wstring> toolbarDropSources;   // the dragged items (fit hints)
    std::wstring toolbarDropProgram;                // a single unpinned program among them
    int dropToolbarApp = -1;                        // app under the drag (index into toolbar_apps)
    bool dropToolbarForce = false;                  // Shift: also types the app does not list
    // 解散文件夹: the recycle that ends each folder's chain, after which the
    // parent is listed afresh.
    struct DissolveStep {
        uint64_t task_id = 0;
        std::wstring parent;
    };
    std::vector<DissolveStep> dissolveSteps;
    // 合并到文件夹: renaming the new folder joins the action's undo step.
    std::wstring groupRenameFolder;
    uint64_t groupRenameUndo = 0;

    // The hover preview card (app_hover_preview.cpp): the file it shows, and
    // what keeps it away after a click, key or wheel until the pointer moves.
    struct HoverPreviewCard {
        bool visible = false;
        int row = -1;                   // source index in the pane's active tab
        int pane = -1;                  // pane slot (hoverPaneIndex)
        std::wstring path, name, type_text;
        DWORD attrs = 0;
        uint64_t size = 0, modified = 0;
        POINT point{};                  // pointer when it opened, client px
        ULONGLONG hidden_at = 0;        // moving on from a shown card: show the next one sooner
        int quiet_row = -1, quiet_pane = -1; // clicked row: no card until the pointer leaves it
        bool wait_move = false;         // keys/wheel: no card until the pointer moves
        POINT quiet_point{};
        bool video = false;             // loops silently in the card
        bool slow = false;              // slow to decode: dwell line and loading sweep
        ULONGLONG shown_at = 0;
        int dwell_row = -1, dwell_pane = -1;
        ULONGLONG dwell_start = 0;
        UINT dwell_ms = 0;
        UINT frame_ms = 0;              // kTimerHoverPreviewFrame interval, 0 when off
    } hoverPreview;
    app::ListTypeAhead listTypeAhead;
    const app::Tab* listTypeAheadTab = nullptr;
    std::wstring listTypeAheadFolder;

    app::WindowTabs window_tabs;
    app::Pane* pane = nullptr;          // focused leaf of the current layout tab
    app::Pane* targetPane = nullptr;    // Shift+D marked destination

    // Multi-window: this window's name and color (window_identity.h). Shown
    // only while two or more windows are open; persisted with the session.
    app::WindowIdentity window_identity;
    // The taskbar dot icon handed to the shell (window_identity_ui.cpp).
    HICON identity_overlay = nullptr;
    // Ctrl+` window switcher: the windows and the selected one while open.
    app::WindowSwitcherState window_switcher;
    // Ctrl+Shift+O window overview: its cards and drag state while open.
    app::WindowOverviewState window_overview;

    fs::SnapshotStore& store = core.store;
    app::WorkerPool& worker = core.worker;
    fs::DirWatchSet watches;
    struct DirNotifyBatch {
        std::wstring path;
        bool overflow = false;
        std::vector<fs::DirNotifyEvent> events;
    };
    std::mutex notify_mu;
    std::vector<DirNotifyBatch> notify_queue;
    struct CoalescedSizePatch {
        std::wstring path;
        std::wstring name;
        ULONGLONG due = 0;
    };
    std::vector<CoalescedSizePatch> size_patches;
    ULONGLONG last_unc_poll = 0;

    app::SidebarModel sidebar;
    std::shared_ptr<SidebarRefreshLoad> sidebarRefresh;
    std::shared_ptr<NetworkLocationLoad> networkLocations;
    fs::RecycleBinInfo recycle_info;
    // SHQueryRecycleBin and $I files lag IFileOperation; retry occupancy/list
    // after recycle mutations and ignore occupancy that still matches the
    // pre-mutation count while an optimistic update is showing.
    ULONGLONG recycle_refresh_at = 0;
    int recycle_refresh_left = 0;
    uint64_t recycle_ignore_items = 0;
    bool recycle_info_guard = false;
    uint32_t sidebarCollapsedMask = 0;
    ULONGLONG sidebarPeekArmAt = 0;     // rail hover start; 0 = not armed
    uint32_t sidebarHiddenMask = 0;  // Section menu: hidden groups are not drawn.
    // Section display order (logical SidebarSectionId values). Header drags
    // rewrite it; the masks above are indexed by id, so they survive a reorder.
    std::vector<int> sidebarOrder = app::DefaultSidebarOrder();
    // Built-in quick-access links switched off in the section menu.
    uint32_t sidebarQuickAccessHiddenMask = 0;
    bool starredExpanded = true;
    float sidebarScroll = 0.0f;
    // Title-bar clock: redraw when the minute changes; poll schedules half as
    // often. Both live per window, the data is process-wide.
    int clockMinuteKey = -1;
    ULONGLONG scheduleCheckedAt = 0;
    app::StagingTray& tray = core.tray;
    app::PlacesCatalog& places = core.places;
    app::ContextMenuPrefs& ctxMenuPrefs = core.ctxMenuPrefs;
    // Explorer COM/static menu session, caches, and delayed refresh state.
    app::ContextMenuController& context_menu = core.context_menu;
    app::AppPrefs& appPrefs = core.appPrefs;
    app::SearchHistory& searchHistory = core.searchHistory;
    app::SearchHistoryWriter& searchHistoryWriter = core.searchHistoryWriter;
    // Folders the user visited: the address bar's history dropdown.
    app::LocationHistory& locationHistory = core.locationHistory;
    app::SettingsController& settings = core.settings;
    app::ScheduleStore& schedule = core.schedule;
    app::UpdateChecker& update_checker = core.update_checker;
    app::UpdateResult& update_result = core.update_result;
    bool& update_result_ready = core.update_result_ready;
    app::UpdateInstaller& update_installer = core.update_installer;
    DWORD& update_install_error = core.update_install_error;
    ULONGLONG next_update_progress_paint = 0;
    ULONGLONG next_update_check = GetTickCount64() + 15000;
    // Background preview pack updates (TickUpdates): half a minute after
    // start, then every pack update interval.
    ULONGLONG next_pack_update_check = GetTickCount64() + 30000;
    std::wstring notified_update_version;
    int settingsReleaseExpanded = 0;   // Settings > About release-note row that is open, -1 none
    std::wstring whatsNewVersion;      // set once after an upgrade; toast shown at whatsNewAt
    ULONGLONG whatsNewAt = 0;
    app::TabController tabs;
    app::TrayController& tray_controller = core.tray_controller;
    bool hidden_to_tray = false;       // the close button hid the window (tray_reveal.h)
    GlobalSearchHotkey& globalSearchHotkey = core.globalSearchHotkey;
    GlobalSearchWindow& globalSearchWindow = core.globalSearchWindow;
    app::SingleInstanceCoordinator& single_instance = core.single_instance;
    ui::BloomAccentPicker bloom_accent;
    uint64_t& tagAdsResultRevision = core.tagAdsResultRevision;
    std::unordered_set<std::wstring>& tagAdsDiscoveryQueued = core.tagAdsDiscoveryQueued;
    std::unordered_set<std::wstring>& tagAdsDiscoveryChecked = core.tagAdsDiscoveryChecked;
    index::IndexClient& index = core.index;
    app::FolderSizes& folderSizes = core.folderSizes;
    ChangeTrackingUi& changes = core.changes;
    index::NetworkAgentClient& networkIndex = core.networkIndex;
    index::ContentSearchClient& contentSearch = core.contentSearch;
    std::shared_ptr<ContentSelectionAction> contentSelectionAction;
    index::ContentSearchClient& duplicateSearch = core.duplicateSearch;
    app::DuplicateScanSession duplicateScan;
    uint64_t dup_view_epoch = 0;
    std::wstring dup_view_language;
    std::vector<ui::DuplicateGroupView> dup_view_cache;
    std::vector<index::VolumeInfo>& dup_volume_cache = core.dup_volume_cache;
    ULONGLONG& dup_volume_cache_tick = core.dup_volume_cache_tick;
    bool& dup_volume_cache_pending = core.dup_volume_cache_pending;
    app::SavedSearchStore& savedSearches = core.savedSearches;
    using PendingIndexSearch = AppCore::PendingIndexSearch;
    std::unordered_map<uint32_t, PendingIndexSearch>& pendingIndexSearches = core.pendingIndexSearches;
    LiveNetworkSearchSessions& liveNetworkSearches = core.liveNetworkSearches;
    std::vector<index::Hit> paletteHits;
    size_t paletteTotal = 0;
    std::wstring paletteQuery;
    // Extension commands shown by the command palette; refreshed when it opens.
    std::vector<std::pair<int, std::wstring>> palettePluginCommands;
    std::wstring paletteIssuedNeedle;
    std::wstring paletteIssuedPrefix;
    bool paletteIssuedFolders = false;
    uint32_t paletteSearchId = 0;
    // Live match count for the open advanced-search dialog.
    uint32_t advancedCountId = 0;
    HWND advancedCountHwnd = nullptr;
    // Session autosave: last written JSON, so unchanged state is never rewritten.
    std::wstring sessionSavedJson;
    // Shutdown messages can arrive while WM_CREATE is rolling back.
    bool updateSessionPrepared = false;
    bool restoreUpdateSession = false;
    std::wstring prefsSavedJson;
    ULONGLONG sessionAutosaveCheck = 0;
    uint32_t& nextIndexReq = core.nextIndexReq;
    bool paletteSearching = false;
    app::UncProbeScheduler probe_scheduler;
    std::wstring probeUnc;
    std::vector<std::wstring> probeQueue;

    bool darkMode = false;
    // Window has focus; the active tab keeps its gradient only while active.
    bool windowActive = true;
    unsigned settingsExpanded = ui::kSettingsDefaultExpandedMask;
    // Settings > 快捷键: the row waiting for a key, or -1 (shortcut_map.h).
    int shortcutCapture = -1;
    std::wstring shortcutCaptureHint;
    ui::ThemeMode themeOverride = ui::ThemeMode::Auto;
    bool safeMode = false;
    bool startupComplete = false; // WM_CREATE committed loaded/restored state; rollback must not save.
    bool isolatedTest = false;
    bool isolatedTestPersist = false; // selftest builds: test instance saves into LULING_TEST_DATA_DIR
    bool contentIndexObserver = false;
    D2D1_COLOR_F accentColor;
    // 鹿铃助手 (ai_assistant.h).
    AiAssistantState aiAssistant;
    float scale = 1.0f;
    bool maximized = false;
    bool backdropActive = true;

    bool showFps = false;
    bool forceStatusPerformance = false; // --fps for this process only
    double lastFrameMs = 0.0;
    double lastFps = 0.0;
    std::chrono::steady_clock::time_point lastFrameTime;
    std::deque<std::chrono::steady_clock::time_point> fpsWindow; // recent Present times
    double processCpuPercent = 0.0;
    double workingSetMb = 0.0;
    ULONGLONG processSampleTick = 0;
    uint64_t lastProcessTime100ns = 0;

    int hoverRow = -1;
    int hoverPaneIndex = -1;
    ULONGLONG ctxHoverSince = 0;
    std::wstring ctxHoverPrefetched;
    int dropPaneIndex = -1;
    bool dropHeader = false;            // drop on pane title bar → open folder
    bool scrollbarHovered = false;
    bool scrollbarDragging = false;
    bool scrollbarHorizontal = false;
    bool scrollbarSidebar = false;
    bool scrollbarSettings = false;  // settings page scrollbar drag (#166/#196)
    // 扩展商店: which tab (浏览商店 / 已安装扩展 / 管理增强包) is open.
    int settingsStoreTab = 0;
    int settingsStoreFilter = 0;  // 0 all, 1 archives, 2 preview, 3 search, 4 ai, 5 other
    int scrollbarDragStartX = 0;
    int scrollbarDragStartY = 0;
    float scrollbarGrabOffset = 0.0f;
    float scrollbarDragStartScroll = 0.0f;
    float scrollbarHoverWidth = 0.0f;
    // Sidebar scrollbar shows while scrolling or hovered, then fades (#44).
    bool sidebarScrollbarHot = false;
    float sidebarScrollSeen = 0.0f;
    app::ScrollbarFade sidebarScrollbarFade;

    bool splitterDragging = false;
    int splitterDragIndex = -1;
    D2D1_RECT_F splitterParentBounds{};
    app::SplitOrientation splitterOrientation = app::SplitOrientation::Vertical;
    std::vector<app::SplitContainer*> splitterNodes;

    bool columnResizing = false;
    int columnResizeIndex = -1;
    int columnResizePane = -1;

    // Column view divider drag and click bookkeeping (app_column_view.cpp).
    bool stripResizing = false;
    int stripResizePane = -1;
    int stripResizeColumn = -1;
    int stripResizeStartX = 0;
    float stripResizeStartDip = 0.0f;
    ULONGLONG stripClickTick = 0;
    bool stripHScrolling = false;        // ancestor scrollbar thumb drag
    float stripHScrollStartDip = 0.0f;   // scroll_from_right_dip at press
    float stripHScrollRatio = 0.0f;      // strip px per thumb px
    float stripHScrollMaxDip = 0.0f;

    bool tabDragPending = false;
    bool tabDragging = false;
    int tabDragIndex = -1;               // window_tabs.items index of the dragged tab
    POINT tabDragStartPt{};
    int tabDragLastX = 0;
    float tabDragPressLeft = 0.0f;       // rest-slot left at press (for grab-offset follow)
    float tabDragFloatLeft = 0.0f;       // dragged tab left (px, cursor-delta driven)
    float tabFlowLeft = 0.0f;            // tab strip rest range / slot geometry (px)
    float tabFlowRight = 0.0f;
    float tabSlotW = 0.0f;
    float tabPitch = 0.0f;
    std::vector<int> tabOrder;           // display position -> window_tabs.items index
    int tabDragRunPos = 0;               // run start within tabOrder (group drags)
    int tabDragRunLen = 1;               // >1: the whole group run moves as a block
    bool tabDragFromChip = false;        // drag started on the group chip
    int tabDragGroupId = 0;              // chip drag: app::TabGroup::id
    float tabDragSlots = 1.0f;           // visual width of the drag block in slots
    float tabDragBlockW = 0.0f;          // >0: collapsed chip drag block (chip+gap, px)
    // Another window is being dragged over this tab strip: where its tabs
    // would land (-1: nowhere). Drawn as a bar where the tabs would go.
    int windowDropIndex = -1;
    // A press on a split's pane header: a drag pulls that pane out (pane_detach.h).
    bool paneDragPending = false;
    int paneDragSlot = -1;
    POINT paneDragStartPt{};
    struct TabTrack { float start = 0.0f; int durationMs = 150; std::chrono::steady_clock::time_point t0; };
    std::unordered_map<const app::LayoutTab*, TabTrack> tabTracks;
    std::unordered_map<const app::LayoutTab*, float> tabOffsets;
    // Chip slide channel (px, key = app::TabGroup::id) for collapsed-group
    // drags: chips are px-positioned, so slot-unit tab offsets can't move them.
    std::unordered_map<int, TabTrack> chipTracks;
    std::unordered_map<int, float> chipOffsets;

    // Smooth scroll animation.
    bool scrollAnimating = false;
    float scrollTargetY = 0.0f;
    float scrollTargetX = 0.0f;
    bool scrollHorizontal = false;
    std::chrono::steady_clock::time_point scrollLastUpdateTime;
    // Keep wheel input visually attached to the content. A longer response
    // reads as lag when a frame is already close to the 16.7 ms budget.
    static constexpr double kScrollResponseMs = 28.0;

    ShotRequest shot;
    std::wstring open_path;   // folder to open as a new tab after session restore
    // Multi-window: a window opened by OpenLulingWindow starts at this folder
    // instead of restoring the session.
    bool has_window_start = false;
    std::wstring window_start_path;
    // A window reopened from the session (multi-window).
    std::optional<app::WindowSessionSnapshot> window_restore;
    // The first window keeps the session's other windows for
    // WM_OPEN_SESSION_WINDOWS.
    std::vector<app::WindowSessionSnapshot> session_extra_windows;
    // A tab that moves into this window instead of a first tab opening.
    AppState* window_adopt_from = nullptr;
    size_t window_adopt_index = 0;
    bool restart_launch = false; // --restart: wait for the old process before claiming the singleton
    // --new-window: the Win+E verb asks for another window; a bare launch
    // (taskbar, Start menu) activates the window already open instead.
    bool new_window_launch = false;
    Timing timing;
    std::wstring session_path;
    std::vector<app::LayoutTabSnapshot> session_layout_tabs;
    std::vector<app::GroupSessionSnapshot> session_tab_groups;
    int session_active_layout_tab = 0;
    std::unordered_map<std::wstring, std::wstring> gitRoots;

    // 1B-2 GUI verification: render the context menu to a PNG, no interaction.
    bool menushot = false;
    std::wstring menushot_out;
    // Menushot variant: pretend the active tab is a search results view.
    bool menushot_search = false;
    // Developer self-check: run one plugin command through the real host and
    // print the result (no permission dialog, no menu interaction).
    std::wstring plugin_run_id;
    std::wstring plugin_run_command;
    // Show the real permission dialog for that command instead of self-checking.
    bool plugin_ask = false;
    // Self-check: ask one plugin column for one path and print the answer.
    std::wstring plugin_column_plugin;
    std::wstring plugin_column_id;
    std::wstring plugin_column_path;
    // Self-check through the UI cache rather than the raw client.
    std::wstring plugin_column_ui_path;
    // Self-check: print the sidebar panels the provider knows about.
    bool plugin_panels_probe = false;
    // Self-check: enable/disable one extension and print the round trip.
    std::wstring ext_toggle_id;
    int ext_toggle_value = -1;
    // GUI verification for the color picker popup (QFluent replica).
    bool colorpickshot = false;
    bool colorpickshot_dark = true;
    std::wstring colorpickshot_out;
    // Smoke test: open the interactive color picker dialog on launch.
    bool colorpickdialog = false;
    // GUI verification for the tray card deck: stage a few files pre-shot.
    bool shot_tray = false;
    int shot_tray_count = 4;
    // GUI verification for 收藏栏: show it without touching the saved prefs.
    bool shot_favorites_bar = false;
    // GUI verification for tab colors: three tabs, red/yellow/blue strips.
    bool shot_tab_colors = false;
    // GUI verification for pinned-tab spacing and the adjacent new-tab button.
    bool shot_pinned_tab = false;
    // GUI verification for the in-place tag rename field frame.
    bool shot_tag_rename = false;
    // GUI verification for the tag drag-reorder: stage a mid-drag frame.
    bool shot_tag_drag = false;
    // GUI verification for a rail hover hint (staged after the message pump).
    bool shot_tooltip = false;
    // GUI verification for the details panel: open it with a pre-selection.
    bool shot_details = false;
    int shot_group = 0;   // --shot-group N: group the shot folder (1 name .. 6 location)
    bool shot_details_multi = false;
    float shot_scale_override = 0.0f;
    bool shot_high_contrast = false;

    std::mutex& resultMutex = core.resultMutex;
    std::queue<app::WorkResult>& results = core.results;

    HWND hwndAddressEdit = nullptr;
    bool addressEditing = false;
    bool addressSearching = false;
    bool searchHistoryOpen = false;
    bool searchScopePending = false;
    bool sidebarResizing = false;
    bool addressSearchComposing = false;
    ULONGLONG addressLiveDue = 0;
    ULONGLONG addressHistoryDue = 0;
    // Address-bar path completion: the popup keeps its own re-entry flag, and
    // the one level of the folder it lists is cached so the filter callback
    // never touches the disk.
    bool addressCompleting = false;
    ULONGLONG addressCompleteDue = 0;
    std::wstring addressCompleteDir;
    std::vector<fs::DirEntry> addressCompleteEntries;
    std::wstring addressLiveContext;
    std::wstring addressHistoryPath;
    bool addressSearchCurrent = false;
    bool addressSearchContent = false;
    bool searchOptionsPending = false;
    ULONGLONG contentStatusTick = 0;
    std::wstring contentStatusText;
    bool pinyinReadyLast = false;
    std::wstring addressSearchRoot;
    // Query shown when the search box was opened; the first Esc returns to it.
    std::wstring addressSearchEntryText;
    // Middle-click tabs open after the opener, in click order (browser style).
    const void* backgroundTabOpener = nullptr;
    size_t backgroundTabRun = 0;
    // Attention luling on a tab reused instead of opening a duplicate (key is
    // only compared, never dereferenced).
    const app::LayoutTab* tabFlashKey = nullptr;
    ULONGLONG tabFlashAt = 0;
    uint64_t tagGroupsRevision = 0;  // tag catalog revision last published for grouping
    float addressSearchAnimation = 0.0f;
    float addressScopeAnimation = 0.0f;
    ULONGLONG addressAnimationTick = 0;
    bool addressIgnoreKillFocus = false;
    HWND hwndFilterEdit = nullptr;
    bool filterEditing = false;
    bool filterIgnoreKillFocus = false;
    bool filterFocusPending = false;
    bool filterSelectMode = false;
    std::wstring filterSelectRestore;
    std::wstring filterCue;

    // Stage 1B-1: ops layer (queue + undo), inline rename overlay.
    ops::OpsManager& ops = core.ops;
    std::wstring pending_undo_json; // loaded from session, imported in WM_CREATE
    uint64_t opsCompleted = 0;
    std::unique_ptr<ui::FileOperationWindow> operationWindow;
    uint64_t operationUiTaskId = 0;
    uint64_t operationDismissedTaskId = 0;
    uint64_t conflictUiToken = 0;
    uint64_t lockPromptTaskId = 0;   // failed op whose "file in use" prompt was shown
    bool operationAutoShown = false;
    bool operationPinnedByUser = false;
    std::chrono::steady_clock::time_point operationStartedAt{};
    std::chrono::steady_clock::time_point operationFinishedAt{};
    HWND hwndRenameEdit = nullptr;
    int renameIndex = -1;
    bool renameIgnoreKillFocus = false;
    bool renameClickCandidate = false;
    app::Pane* renameClickPane = nullptr;
    app::Tab* renameClickTab = nullptr;
    int renameClickIndex = -1;
    ULONGLONG renameClickDue = 0;
    ULONGLONG renameClickStarted = 0;
    std::wstring renameClickPath;
    // 单击打开: the row pressed, opened on release when the pointer stayed put.
    struct SingleClickOpenState {
        bool pending = false;
        int index = -1;
        app::Pane* pane = nullptr;
        app::Tab* tab = nullptr;
        uint64_t generation = 0;
        POINT at{};
        ULONGLONG opened_at = 0;   // swallows the second click of a double click
    };
    SingleClickOpenState singleClickOpen;
    HWND hwndTagRenameEdit = nullptr;
    app::TagId tagRenameId;
    bool tagRenameIgnoreKillFocus = false;
    HFONT editFont = nullptr;
    HBRUSH editBrush = nullptr;

    // Stage 1B-2: Fluent menus, OLE drag & drop, breadcrumb segments.
    std::unique_ptr<ui::FluentMenu> menu;
    ui::WindowDropTarget* dropTarget = nullptr; // ref held by RegisterDragDrop
    int breadcrumbHover = -1;
    int hoverRegion = 0;
    // Press started on the pinned parent row: the release goes up a level
    // instead of selecting whatever row the new listing puts under the cursor.
    bool stickyParentPress = false;
    // Appearance › 主题色 › 自定义颜色 is expanded (not persisted: the panel
    // opens on demand and the chosen color itself lives in app.json).
    bool accentEditorOpen = false;
    // Inline file tree: token of the expanded-folder change poll in flight,
    // and when the last poll started (GetTickCount64).
    UINT_PTR treeStampToken = 0;
    uint64_t treeStampCheckedAt = 0;
    int hoverControlIndex = -1;
    int hoverSubIndex = -1;
    ULONGLONG hoverSince = 0;
    POINT hoverPoint{};
    std::wstring tooltipText;
    std::wstring hoverPath;
    // Name of the hovered sidebar row or section: the collapsed rail shows icons
    // only, so its tooltips read this.
    std::wstring hoverLabel;

    // Drag-over feedback state (rendered via WindowViewModel).
    int dropRow = -1;
    int dropBreadcrumb = -1;
    int dropSidebar = -1;
    bool dropTray = false;
    bool dropQuickAccess = false;  // folders over the Quick access header: pin
    bool dropFavorites = false;    // over the favorites bar: star the dropped items
    int favoritesFocus = -1;       // F6 put the keyboard on the favorites bar (-1 = elsewhere)
    std::wstring dropBadge;
    float dropBadgeX = 0.0f;
    float dropBadgeY = 0.0f;
    bool dropBadgeMove = false;
    bool trayDragOut = false;          // tray contents are being dragged out (not a tray target)
    ULONGLONG trayProbeAt = 0;         // last staging-tray existence probe (UI timer, 2 s)
    bool trayCompare = false;          // two-file compare table replaces the card stack
    std::unique_ptr<app::TrayCompareMetadata> trayMetadata;
    std::shared_ptr<TrayCompareJob> trayCmpJob; // on-demand byte comparison
    std::shared_ptr<TrayTextProbe> trayTextProbe; // text/binary probe for "view diff"
    std::unique_ptr<ui::TextDiffWindow> textDiff; // stand-alone text compare window
    // Panes as shell windows for "open file location" (shell_window_sync.h).
    std::unique_ptr<app::ShellWindowRegistry>& shell_windows = core.shell_windows;
    std::vector<app::ShellWindowEntry> shell_windows_published;
    std::unique_ptr<app::ExplorerWindowTakeover>& explorer_takeover = core.explorer_takeover;
    // One-time teaching bubbles (tips_seen bits in appPrefs).
    int teachTip = -1;                 // visible tip, -1 = none
    int teachCandidate = -1;           // trigger currently holding
    ULONGLONG teachCandidateSince = 0;
    ULONGLONG teachShownAt = 0;
    bool teachShownThisSession = false; // at most one tip per launch
    std::wstring dropDestDir;                 // resolved drop destination ("" = none/tray)
    // Set when the row under the pointer is an .exe / .lnk: this drag means "open
    // the dropped files with that program", not a move into a folder.
    std::wstring dropOpenWith;

    // Spring-loaded folder enter during drag-over (ui.md §7.8).
    int springRow = -1;
    ULONGLONG springStart = 0;
    bool springEntered = false;

    // Drag-out bookkeeping.
    bool dragPending = false;
    POINT dragStartPt{};
    int clickCollapseIndex = -1;
    bool clickToggleOnRelease = false;

    // Tag drag-reorder gesture (sidebar 标签组), QFluentKit TabBar model:
    // the dragged tag follows cursor deltas 1:1, swaps with a sibling when its
    // edge crosses the sibling's center (sibling slides 150 ms InOutQuad), and
    // on release slides home with a distance-proportional duration.
    bool tagDragPending = false;
    bool tagDragActive = false;
    POINT tagDragStartPt{};
    int tagDragTag = -1;                 // places.tags index of the dragged tag
    std::wstring tagDragPath;            // luling:tag:<index> at press time
    int tagDragLastY = 0;
    float tagDragGrabDy = 0.0f;          // cursor y minus dragged slot top at activation
    float tagDragFloatTop = 0.0f;        // dragged slot top (px, cursor-delta driven)
    float tagDragY = 0.0f;               // dragged slot center for the renderer
    float tagFlowTop = 0.0f;             // tag flow range / slot geometry (px)
    float tagFlowBottom = 0.0f;
    float tagSlotH = 0.0f;
    float tagPitch = 0.0f;
    std::vector<int> tagOrder;           // display position -> places.tags index
    struct TagTrack { float start = 0.0f; int durationMs = 150; std::chrono::steady_clock::time_point t0; };
    std::unordered_map<std::wstring, TagTrack> tagTracks; // label -> slide track (slot units)
    std::unordered_map<std::wstring, float> tagOffsets;   // label -> current offset (slot units)
    // Insertion indicator line at the tentative gap's top edge; chases the
    // target slot with the same 180ms easeOutCubic as the sibling slides.
    bool tagGapVisible = false;
    float tagGapLineY = 0.0f;            // current animated position (px)
    float tagGapFrom = 0.0f;
    float tagGapTo = 0.0f;
    std::chrono::steady_clock::time_point tagGapT0{};

    bool starDragPending = false;
    bool starDragActive = false;
    POINT starDragStartPt{};
    std::wstring starDragPath;
    size_t starDragTarget = 0;

    // Sidebar section header drag: reorders the sections. The dragged section
    // stays in place (drawn raised) while an insertion line shows the new slot.
    bool groupDragPending = false;
    bool groupDragActive = false;
    POINT groupDragStartPt{};
    int groupDragId = -1;                // SidebarSectionId being dragged
    int groupDragToIndex = -1;           // target slot in sidebarOrder
    float groupGapLineY = 0.0f;          // insertion indicator (px, 0 = hidden)
    bool groupGapVisible = false;
    // Set when the press came from a header-less section's own row (starred root,
    // OneDrive account): a plain click navigates there instead of folding.
    std::wstring groupDragPath;
    // The press came from a navigable header's title (#80): a plain click opens
    // groupDragPath even when it is empty (This PC).
    bool groupDragNavigate = false;

    // Quick-access pin drag: pinned folders reorder inside the section.
    bool pinDragPending = false;
    bool pinDragActive = false;
    POINT pinDragStartPt{};
    std::wstring pinDragPath;
    int pinDragRun = -1;                 // slot.run of the dragged row (highlight)
    int pinDragToIndex = -1;             // target position among the pins
    float pinGapLineY = 0.0f;
    bool pinGapVisible = false;

    // Staging tray card stack: per-card animation state keyed by item path.
    // TickTrayDeck advances it on the 16 ms UI timer; the renderer receives
    // the current pose through WindowViewModel::tray_deck (TrayStackGeometry
    // maps it to pixels for both drawing and hit testing).
    enum class TrayMotion : uint8_t { None, ThrowOut, ThrowBack, Spring };
    enum class TrayExit : uint8_t { Fade, Tumble, Return };
    struct TrayCardAnim {
        std::wstring name;      // cached so exiting ghosts can still draw
        std::wstring folder;
        DWORD attrs = 0;
        bool is_dir = false;
        bool missing = false;
        bool cut = false;
        uint64_t size = 0;
        bool ghost = false;     // left the stack window, playing its exit
        TrayExit exit = TrayExit::Fade;
        ULONGLONG exit_started = 0;
        ULONGLONG exit_delay = 0;   // ms, staggered clear
        float exit_opacity = 1.0f;
        float depth = 0.0f;     // eases toward the window index (0 = top)
        float hover = 0.0f;     // 0..1 top-card lift + close badge
        float appear = 1.0f;    // 0 = dropping in, eases to 1
        float opacity = 1.0f;
        float fly = 0.0f;       // card widths
        float dx = 0.0f;        // DIPs
        float dy = 0.0f;
        float angle = 0.0f;     // degrees
        float shrink = 1.0f;
        TrayMotion motion = TrayMotion::None;
        ULONGLONG motion_started = 0;
        float from_fly = 0.0f, from_dx = 0.0f, from_dy = 0.0f, from_angle = 0.0f;
        float to_fly = 0.0f, to_dy = 0.0f, to_angle = 0.0f;
    };
    struct TrayPuff {
        ULONGLONG start = 0;
        float angle = 0.0f;
        float dist = 0.0f;
        float size = 1.0f;
    };
    struct TrayExitHint {
        TrayExit exit = TrayExit::Tumble;
        ULONGLONG delay = 0;
    };
    // Press-and-hold on the top card: follow the pointer, fling to the back.
    struct TrayDrag {
        bool pending = false;   // button down on the top card, not moved yet
        bool active = false;    // moved past the slop: card follows the pointer
        std::wstring path;
        int x0 = 0, y0 = 0;
        int last_x = 0;
        ULONGLONG last_t = 0;
        float vx = 0.0f;        // DIP/ms, smoothed
        float dx = 0.0f;        // DIPs
        float dy = 0.0f;
    };
    std::unordered_map<std::wstring, TrayCardAnim> trayCards;
    std::vector<TrayPuff> trayPuffs;
    std::unordered_map<std::wstring, TrayExitHint> trayExitHints; // consumed by the next tick
    TrayDrag trayDrag;
    std::wstring trayRaisePath; // stepping back: this card drops in on top
    float trayOpen = 0.0f;      // eased drag-over highlight
    float traySpread = 0.0f;    // eased stack fan-out while hovered
    ULONGLONG trayLastTick = 0;
    int trayDeckOffset = 0;     // cyclic index of the top card (newest-first order)
    int trayWheelAccum = 0;     // sub-notch wheel delta accumulator
    size_t trayDeckLastTotal = 0; // collect detection (stack resets to newest)

    // Right details panel (view-menu toggle, session-persisted).
    bool showDetailsPanel = false;
    float detailsPanelWidth = 340.0f;
    bool detailsPanelResizing = false;
    float detailsScroll = 0.0f;
    bool detailsPreviewOnly = false;
    // Preview generation on/off: off skips the preview child process entirely,
    // so no decode work happens for the selection at all.
    bool detailsPreviewEnabled = true;
    bool detailsPreviewPanning = false;
    float detailsPreviewExpansion = 0.0f;
    float detailsPreviewExpansionFrom = 0.0f;
    ULONGLONG detailsPreviewFoldStart = 0;
    // Collapsible sections: bit 0基本信息 1属性 2标签 3安全 4其他; 安全/其他 default collapsed.
    uint32_t detailsCollapsedMask = (1u << 1) | (1u << 3) | (1u << 4);
    // Per-selection probe cache (file times + star state), keyed by path.
    std::wstring detailsSelPath;
    bool detailsSelValid = false;
    FILETIME detailsCreated{}, detailsModified{}, detailsAccessed{};
    bool detailsStarred = false;
    std::wstring detailsTypeName; // shell type name (SHGFI_TYPENAME)
    // Async security/volume meta for the 安全/其他 sections (WM_DETAILS_META).
    std::wstring detailsMetaPath;
    std::wstring detailsOwner, detailsPermissions;
    std::wstring detailsDrive, detailsFileSystem, detailsFreeSpace;
    // Folder size walk (background; cancelled and restarted on selection change).
    std::mutex detailsSizeMutex;
    std::condition_variable detailsSizeCv;
    std::thread detailsSizeThread;
    std::atomic<uint64_t> detailsSizeGeneration{0};
    bool detailsSizeStop = false;
    std::wstring detailsSizeRequested; // path being walked ("" = idle)
    struct DetailsSizeResult {
        std::wstring path;
        uint64_t size = 0, files = 0, dirs = 0;
        bool done = false;
    } detailsSize;

    // Rubber-band (marquee) selection in the file list.
    bool marqueePending = false;
    bool marqueeActive = false;
    bool marqueeAdditive = false;
    app::Pane* blankClickPane = nullptr;
    app::Tab* blankClickTab = nullptr;
    uint64_t blankClickGeneration = 0;
    app::Pane* blankDoublePane = nullptr;
    app::Tab* blankDoubleTab = nullptr;
    uint64_t blankDoubleGeneration = 0;
    DWORD blankDoubleTime = 0;
    POINT blankDoublePoint{};
    bool blankDoublePending = false;
    POINT marqueeStart{};
    POINT marqueeCur{};
    std::unordered_set<int> marqueeBase;

    // Cut state mirrored into list rows (ui.md §5.2 rule 6: 55% opacity).
    std::vector<std::wstring> cutPaths;
    ULONGLONG next_folder_validate = 0;
    std::wstring launched_select_name;
    bool launched_select_newest = false;
    ULONGLONG launched_select_until = 0;
    ULONGLONG launched_select_next_try = 0;
    // A finished rename or move into the folder on screen: these names should
    // be selected and scrolled into view once the refreshed listing is there.
    std::vector<std::wstring> reveal_names;
    std::wstring reveal_folder;
    ULONGLONG reveal_until = 0;
    ULONGLONG reveal_next_try = 0;
    // Device namespace items cannot be expressed as CF_HDROP. Copying one keeps
    // the selection here so paste can hand it to IFileOperation.
    std::vector<std::wstring> shellClipboardPaths;
    bool shellClipboardCut = false;
    DWORD pendingCutClipboardSequence = 0;
    std::vector<std::wstring> pendingCutClipboardPaths;
    std::vector<std::wstring> completedCutClipboardPaths;

    // After a "new folder/file" op lands, select it and start renaming.

};

// WM_SHELL_VERBS heap payload (posted by the registry enumeration thread).
struct ShellVerbsResult {
    std::wstring ext;
    std::vector<app::StaticVerb> verbs;
    uint32_t generation = 0;  // ContextMenuController::cache_generation() at request time
};

// WM_SHELL_VERB_SEED heap payload: the machine-wide verb cache, parsed on the
// seeding thread. Stale generations are dropped (a registry change re-seeds).
struct ShellVerbSeed {
    uint32_t generation = 0;
    std::unordered_map<std::wstring, std::vector<app::StaticVerb>> machine;
};

struct ShellCtxItemsPayload {
    std::vector<ops::ShellMenuItem> items;
    bool partial = false;
    std::vector<std::wstring> slow_clsids;
};


// WM_DETAILS_META heap payload (posted by the details-panel probe thread).
// File times + SHGFI_TYPENAME + security/volume must stay off the UI thread —
// BuildVm / DBLCLK hit-test used to block on SHGetFileInfo before OpenWith.
struct DetailsMetaResult {
    std::wstring path;
    bool attrs_valid = false;
    FILETIME created{};
    FILETIME modified{};
    FILETIME accessed{};
    std::wstring type_name;
    app::DetailsMeta meta;
};

inline AppState* GetAppState(HWND hwnd) {
    return reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

inline std::wstring ClipboardPath(const std::wstring& p) {
    return path::StripExtendedPathPrefix(p);
}

// Where process-level notifications go: the hidden host window when it
// exists, else the window that owns the core's service endpoint, falling
// back to this window before either has been claimed.
inline HWND ServiceWindow(const AppState& s) {
    if (s.core.host.Hwnd()) return s.core.host.Hwnd();
    return s.core.service_window ? s.core.service_window : s.hwnd;
}

} // namespace luling