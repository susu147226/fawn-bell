// app_prefs.cpp — Persist general settings; sync 开机自启 with the Run key.
#include "app_prefs.h"
#include "blank_pane_click.h"
#include "startup_launch.h"
#include "default_file_manager.h"
#include "shell_integration_registry.h"
#include "session.h"
#include "../ui/panel_metrics.h"
#include "../ui/tab_gradient.h"
#include "../common/json_utils.h"
#include "../common/hsl_color.h"
#include "../common/config_json.h"
#include "../common/utf8_file.h"
#include "../common/runtime_log.h"
#include <windows.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <algorithm>
#include <cwctype>

#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "shell32.lib")

namespace luling::app {
namespace {

constexpr const wchar_t* kRunKey =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kRunValue = L"Luling";

std::wstring ExePath() {
    wchar_t path[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    return n ? std::wstring(path, n) : L"";
}

} // namespace

namespace {

bool IsStoredWallpaper(const std::wstring& path, const std::wstring& dir) {
    const std::wstring prefix = dir + L"\\";
    if (!path.starts_with(prefix)) return false;
    const std::wstring name = path.substr(prefix.size());
    return name.find_first_of(L"\\/") == std::wstring::npos &&
        (name.starts_with(L"wallpaper.") ||
         (name.starts_with(L"pwp") && name.find(L".tmp.") != std::wstring::npos));
}

} // namespace

void AppPrefs::ResetToDefaults() {
    launch_on_startup = false;
    keep_running_on_close = false;
    tray_hint_shown = false;
    notify_icon_mode = 0;
    open_folders_in_luling = false;
    take_over_win_e = false;
    take_over_this_pc = false;
    integration_enabled = false;
    integration_folders = integration_win_e = integration_this_pc = true;
    integration_configured = false;
    integration_residual = false;
    integration_incomplete = false;
    take_over_explorer_windows = false;
    take_over_explorer_windows_set = false;
    shell_tag_menu = false;
    verify_copies = false;
    show_status_performance = false;
    show_title_clock = true;
    show_pinned_tab_names = true;
    list_smart_date = true;
    list_zebra_rows = true;
    list_size_bar = false;
    list_selection_outline = false;
    list_thumbnail_badges = true;
    folder_sort_mode = 0;
    details_columns = ui::kDetailsColumnsDefault;
    startup_open = 0;
    new_tab_open = 0;
    close_window_with_last_tab = false;
    single_window = false;
    confirm_recycle_delete = false;
    start_in_tray = false;
    home_folder.clear();
    text_render = 0;
    ui_font_scale = 100;
    folder_views.Clear();
    folder_sorts.Clear();
    folder_groups.Clear();
    search_pinyin = true;
    global_search_enabled = false;
    global_search_modifiers = 1;
    global_search_key = 32;
    show_hidden_files = false;
    show_protected_os_files = false;
    blank_click_action = kBlankClickOff;
    collision_policy = 0;
    single_click_open = false;
    list_checkboxes = false;
    show_hidden_shares = false;
    explorer_fallback = true;
    mtime_style = 0;
    mtime_days = 7;
    mtime_palette = 0;
    mtime_custom_rgb.clear();
    mtime_dim_old = true;
    mtime_bold_today = false;
    mtime_in_icons = true;
    mtime_folders = false;
    mtime_flash = true;
    cloud_status = true;
    sticky_parent = true;
    tree_view = true;
    svn_status = false;
    change_tracking_enabled = false;
    change_tracking_days = 7;
    theme_mode = -1;
    language = L"system";
    window_effect = L"mica-alt";
    background_image.clear();
    wallpaper_look = 50;
    wallpaper_blur = 14;
    row_height = 34;
    sidebar_width = 224;
    address_search_current = false;
    address_search_content = false;
    tray_icon_size = 48;
    staging_tray = false;
    show_hints = true;
    auto_check_updates = true;
    tips_seen = 0;
    accent_rgb.clear();
    accent_follow_system = false;
    accent_h = 206;
    accent_s = 100;
    accent_l = 38;
    text_color = -1;
    text_color_secondary = -1;
    custom_tag_colors.clear();
    shortcut_bindings.clear();
    duplicate_scan_scope = 0;
    duplicate_scan_folder.clear();
    duplicate_scan_drive.clear();
}

std::wstring AppPrefs::ToJson() const {
    std::wstring escaped_effect;
    std::wstring escaped_image;
    std::wstring escaped_language;
    std::wstring escaped_home;
    luling::json::Escape(window_effect, escaped_effect);
    luling::json::Escape(home_folder, escaped_home);
    luling::json::Escape(background_image, escaped_image);
    luling::json::Escape(language, escaped_language);
    std::wstring out = L"{\n  \"version\":4,\n  \"launch_on_startup\":";
    out += launch_on_startup ? L"true" : L"false";
    out += L",\n  \"keep_running_on_close\":";
    out += keep_running_on_close ? L"true" : L"false";
    out += L",\n  \"tray_hint_shown\":";
    out += tray_hint_shown ? L"true" : L"false";
    out += L",\n  \"notify_icon_mode\":";
    out += std::to_wstring(notify_icon_mode >= 0 && notify_icon_mode <= 2 ? notify_icon_mode : 0);
    out += L",\n  \"open_folders_in_luling\":";
    out += open_folders_in_luling ? L"true" : L"false";
    out += L",\n  \"integration_enabled\":";
    out += integration_enabled ? L"true" : L"false";
    out += L",\n  \"integration_folders\":";
    out += integration_folders ? L"true" : L"false";
    out += L",\n  \"integration_win_e\":";
    out += integration_win_e ? L"true" : L"false";
    out += L",\n  \"integration_this_pc\":";
    out += integration_this_pc ? L"true" : L"false";
    out += L",\n  \"take_over_explorer_windows\":";
    out += take_over_explorer_windows ? L"true" : L"false";
    out += L",\n  \"take_over_explorer_windows_set\":";
    out += take_over_explorer_windows_set ? L"true" : L"false";
    out += L",\n  \"dialog_takeover\":";
    out += dialog_takeover ? L"true" : L"false";
    out += L",\n  \"shell_tag_menu\":";
    out += shell_tag_menu ? L"true" : L"false";
    out += L",\n  \"verify_copies\":";
    out += verify_copies ? L"true" : L"false";
    out += L",\n  \"show_status_performance\":";
    out += show_status_performance ? L"true" : L"false";
    out += L",\n  \"show_title_clock\":";
    out += show_title_clock ? L"true" : L"false";
    out += L",\n  \"show_pinned_tab_names\":";
    out += show_pinned_tab_names ? L"true" : L"false";
    out += L",\n  \"list_smart_date\":";
    out += list_smart_date ? L"true" : L"false";
    out += L",\n  \"list_zebra_rows\":";
    out += list_zebra_rows ? L"true" : L"false";
    out += L",\n  \"list_size_bar\":";
    out += list_size_bar ? L"true" : L"false";
    out += L",\n  \"list_tag_name_color\":";
    out += list_tag_name_color ? L"true" : L"false";
    out += L",\n  \"list_selection_outline\":";
    out += list_selection_outline ? L"true" : L"false";
    out += L",\n  \"list_thumbnail_badges\":";
    out += list_thumbnail_badges ? L"true" : L"false";
    out += L",\n  \"vertical_tabs\":";
    out += vertical_tabs ? L"true" : L"false";
    out += L",\n  \"tab_gradient\":" + std::to_wstring(tab_gradient);
    out += L",\n  \"tab_gradient_start\":\"" + tab_gradient_start + L"\"";
    out += L",\n  \"tab_gradient_mid\":\"" + tab_gradient_mid + L"\"";
    out += L",\n  \"tab_gradient_end\":\"" + tab_gradient_end + L"\"";
    out += L",\n  \"sidebar_collapsed\":";
    out += sidebar_collapsed ? L"true" : L"false";
    out += L",\n  \"folder_sort_mode\":";
    out += std::to_wstring(folder_sort_mode >= 0 && folder_sort_mode <= 2 ? folder_sort_mode : 0);
    out += L",\n  \"details_columns\":";
    out += std::to_wstring(ui::NormalizeDetailsColumns(details_columns));
    out += L",\n  \"startup_open\":";
    out += startup_open == 1 ? L"1" : L"0";
    out += L",\n  \"new_tab_open\":";
    out += new_tab_open == 1 ? L"1" : L"0";
    out += L",\n  \"close_window_with_last_tab\":";
    out += close_window_with_last_tab ? L"true" : L"false";
    out += L",\n  \"single_window\":";
    out += single_window ? L"true" : L"false";
    out += L",\n  \"confirm_recycle_delete\":";
    out += confirm_recycle_delete ? L"true" : L"false";
    out += L",\n  \"start_in_tray\":";
    out += start_in_tray ? L"true" : L"false";
    out += L",\n  \"home_folder\":\"";
    out += escaped_home;
    out += L"\"";
    out += L",\n  \"text_render\":";
    out += std::to_wstring(text_render >= 0 && text_render <= 2 ? text_render : 0);
    out += L",\n  \"ui_font_scale\":";
    out += std::to_wstring(NormalizeUiFontScale(ui_font_scale));
    out += L",\n  \"show_hidden_files\":";
    out += show_hidden_files ? L"true" : L"false";
    out += L",\n  \"show_protected_os_files\":";
    out += show_protected_os_files ? L"true" : L"false";
    out += L",\n  \"search_pinyin\":";
    out += search_pinyin ? L"true" : L"false";
    out += L",\n  \"global_search_enabled\":";
    out += global_search_enabled ? L"true" : L"false";
    out += L",\n  \"global_search_modifiers\":" + std::to_wstring(global_search_modifiers);
    out += L",\n  \"global_search_key\":" + std::to_wstring(global_search_key);
    out += L",\n  \"blank_click_action\":";
    out += std::to_wstring(blank_click_action);
    // Kept for older builds, which only know on/off.
    out += L",\n  \"blank_click_go_back\":";
    out += blank_click_action != kBlankClickOff ? L"true" : L"false";
    out += L",\n  \"collision_policy\":";
    out += std::to_wstring(collision_policy);
    out += L",\n  \"single_click_open\":";
    out += single_click_open ? L"true" : L"false";
    out += L",\n  \"list_checkboxes\":";
    out += list_checkboxes ? L"true" : L"false";
    out += L",\n  \"show_hidden_shares\":";
    out += show_hidden_shares ? L"true" : L"false";
    out += L",\n  \"explorer_fallback\":";
    out += explorer_fallback ? L"true" : L"false";
    out += L",\n  \"mtime_style\":" + std::to_wstring(mtime_style);
    out += L",\n  \"mtime_days\":" + std::to_wstring(mtime_days);
    out += L",\n  \"mtime_palette\":" + std::to_wstring(mtime_palette);
    out += L",\n  \"mtime_custom_rgb\":\"";
    {
        std::wstring escaped_custom;
        luling::json::Escape(mtime_custom_rgb, escaped_custom);
        out += escaped_custom;
    }
    out += L"\"";
    out += L",\n  \"mtime_dim_old\":" + std::wstring(mtime_dim_old ? L"true" : L"false");
    out += L",\n  \"mtime_bold_today\":" + std::wstring(mtime_bold_today ? L"true" : L"false");
    out += L",\n  \"mtime_in_icons\":" + std::wstring(mtime_in_icons ? L"true" : L"false");
    out += L",\n  \"mtime_folders\":" + std::wstring(mtime_folders ? L"true" : L"false");
    out += L",\n  \"mtime_flash\":" + std::wstring(mtime_flash ? L"true" : L"false");
    out += L",\n  \"cloud_status\":" + std::wstring(cloud_status ? L"true" : L"false");
    out += L",\n  \"sticky_parent\":" + std::wstring(sticky_parent ? L"true" : L"false");
    out += L",\n  \"tree_view\":" + std::wstring(tree_view ? L"true" : L"false");
    out += L",\n  \"favorites_bar\":" + std::wstring(favorites_bar ? L"true" : L"false");
    out += L",\n  \"svn_status\":" + std::wstring(svn_status ? L"true" : L"false");
    out += L",\n  \"change_tracking_enabled\":";
    out += change_tracking_enabled ? L"true" : L"false";
    out += L",\n  \"change_tracking_days\":";
    out += std::to_wstring(change_tracking_days == 1 || change_tracking_days == 3 ? change_tracking_days : 7);
    out += L",\n  \"theme_mode\":";
    out += std::to_wstring(theme_mode);
    out += L",\n  \"language\":\"";
    out += escaped_language;
    out += L"\"";
    out += L",\n  \"window_effect\":\"";
    out += escaped_effect;
    out += L"\",\n  \"background_image\":\"";
    out += escaped_image;
    out += L"\",\n  \"row_height\":";
    out += std::to_wstring(row_height);
    out += L",\n  \"sidebar_width\":" + std::to_wstring(sidebar_width);
    out += L",\n  \"address_search_current\":" + std::to_wstring(address_search_current);
    out += L",\n  \"address_search_content\":" + std::to_wstring(address_search_content);
    out += L",\n  \"tray_icon_size\":";
    out += std::to_wstring(tray_icon_size);
    out += L",\n  \"staging_tray\":";
    out += staging_tray ? L"true" : L"false";
    out += L",\n  \"show_hints\":";
    out += show_hints ? L"true" : L"false";
    out += L",\n  \"auto_check_updates\":";
    out += auto_check_updates ? L"true" : L"false";
    out += L",\n  \"tips_seen\":" + std::to_wstring(tips_seen);
    out += L",\n  \"preview_trigger\":" + std::to_wstring(preview_trigger);
    out += L",\n  \"hover_preview_delay_ms\":" + std::to_wstring(hover_preview_delay_ms);
    out += L",\n  \"hover_card_size\":" + std::to_wstring(hover_card_size);
    out += L",\n  \"toolbar_new_primary\":" + std::to_wstring(toolbar_new_primary);
    out += L",\n  \"toolbar_last_new\":" + std::to_wstring(toolbar_last_new);
    out += L",\n  \"toolbar_pins\":" + std::to_wstring(toolbar_pins);
    out += L",\n  \"toolbar_apps\":[";
    for (size_t i = 0; i < toolbar_apps.size(); ++i) {
        std::wstring escaped_app;
        luling::json::Escape(toolbar_apps[i], escaped_app);
        if (i > 0) out += L",";
        out += L"\"" + escaped_app + L"\"";
    }
    out += L"]";
    // Legacy three-level keys stay for older builds reading the same app.json.
    out += L",\n  \"wallpaper_look\":";
    out += std::to_wstring(wallpaper_look < 38 ? 0 : (wallpaper_look < 63 ? 1 : 2));
    out += L",\n  \"wallpaper_blur\":";
    out += std::to_wstring(wallpaper_blur <= 0 ? 0 : (wallpaper_blur <= 21 ? 1 : 2));
    out += L",\n  \"panel_transparency\":" + std::to_wstring(wallpaper_look);
    out += L",\n  \"wallpaper_blur_px\":" + std::to_wstring(wallpaper_blur);
    out += L",\n  \"accent_rgb\":\"";
    {
        std::wstring escaped_accent;
        luling::json::Escape(accent_rgb, escaped_accent);
        out += escaped_accent;
    }
    out += L"\",\n  \"accent_follow_system\":" + std::to_wstring(accent_follow_system);
    out += L",\n  \"accent_h\":" + std::to_wstring(accent_h);
    out += L",\n  \"accent_s\":" + std::to_wstring(accent_s);
    out += L",\n  \"accent_l\":" + std::to_wstring(accent_l);
    out += L",\n  \"text_color\":" + std::to_wstring(text_color);
    out += L",\n  \"text_color_secondary\":" + std::to_wstring(text_color_secondary);
    out += L",\n  \"custom_tag_colors\":[";
    for (size_t i = 0; i < custom_tag_colors.size(); ++i) {
        wchar_t hex[8]{};
        swprintf_s(hex, L"%06X", custom_tag_colors[i] & 0x00FFFFFFu);
        if (i > 0) out += L",";
        out += L"\"";
        out += hex;
        out += L"\"";
    }
    out += L"],\n  \"shortcuts\":[";
    for (size_t i = 0; i < shortcut_bindings.size(); ++i) {
        if (i > 0) out += L",";
        out += L"\"";
        out += std::to_wstring(shortcut_bindings[i]);
        out += L"\"";
    }
    out += L"],\n  \"duplicate_scan_scope\":";
    out += std::to_wstring(duplicate_scan_scope);
    out += L",\n  \"duplicate_scan_folder\":\"";
    {
        std::wstring escaped;
        luling::json::Escape(duplicate_scan_folder, escaped);
        out += escaped;
    }
    out += L"\",\n  \"duplicate_scan_drive\":\"";
    {
        std::wstring escaped;
        luling::json::Escape(duplicate_scan_drive, escaped);
        out += escaped;
    }
    out += L"\",\n  \"last_seen_version\":\"";
    {
        std::wstring escaped;
        luling::json::Escape(last_seen_version, escaped);
        out += escaped;
    }
    out += L"\",\n  \"tray_dests\":\"";
    {
        std::wstring escaped;
        luling::json::Escape(tray_dests, escaped);
        out += escaped;
    }
    out += L"\"";
    folder_views.AppendJson(out);
    folder_sorts.AppendJson(out);
    folder_groups.AppendJson(out);
    out += L"\n}\n";
    return out;
}

bool AppPrefs::FromJson(const std::wstring& json) {
    if (!luling::json::ValidConfigObject(json)) return false;
    folder_views.ReadJson(json);
    folder_sorts.ReadJson(json);
    folder_groups.ReadJson(json);
    launch_on_startup = luling::json::ExtractBool(json, L"launch_on_startup", false);
    keep_running_on_close = luling::json::ExtractBool(json, L"keep_running_on_close", false);
    tray_hint_shown = luling::json::ExtractBool(json, L"tray_hint_shown", false);
    notify_icon_mode = luling::json::ExtractInt(json, L"notify_icon_mode", 0);
    if (notify_icon_mode < 0 || notify_icon_mode > 2) notify_icon_mode = 0;
    open_folders_in_luling = luling::json::ExtractBool(json, L"open_folders_in_luling", false);
    take_over_explorer_windows = luling::json::ExtractBool(json, L"take_over_explorer_windows", false);
    take_over_explorer_windows_set =
        luling::json::ExtractBool(json, L"take_over_explorer_windows_set", false);
    dialog_takeover = luling::json::ExtractBool(json, L"dialog_takeover", false);
    integration_configured = json.find(L"\"integration_enabled\"") != std::wstring::npos;
    integration_enabled = luling::json::ExtractBool(json, L"integration_enabled", false);
    integration_folders = luling::json::ExtractBool(json, L"integration_folders", true);
    integration_win_e = luling::json::ExtractBool(json, L"integration_win_e", true);
    integration_this_pc = luling::json::ExtractBool(json, L"integration_this_pc", true);
    shell_tag_menu = luling::json::ExtractBool(json, L"shell_tag_menu", false);
    verify_copies = luling::json::ExtractBool(json, L"verify_copies", false);
    show_status_performance = luling::json::ExtractBool(json, L"show_status_performance", false);
    show_title_clock = luling::json::ExtractBool(json, L"show_title_clock", true);
    show_pinned_tab_names = luling::json::ExtractBool(json, L"show_pinned_tab_names", true);
    list_smart_date = luling::json::ExtractBool(json, L"list_smart_date", true);
    list_zebra_rows = luling::json::ExtractBool(json, L"list_zebra_rows", true);
    list_size_bar = luling::json::ExtractBool(json, L"list_size_bar", false);
    list_tag_name_color = luling::json::ExtractBool(json, L"list_tag_name_color", false);
    list_selection_outline = luling::json::ExtractBool(json, L"list_selection_outline", false);
    list_thumbnail_badges = luling::json::ExtractBool(json, L"list_thumbnail_badges", true);
    vertical_tabs = luling::json::ExtractBool(json, L"vertical_tabs", false);
    tab_gradient = std::clamp(luling::json::ExtractInt(json, L"tab_gradient", 1), 0,
                              ui::kTabGradientCount);
    tab_gradient_start = luling::json::ExtractString(json, L"tab_gradient_start", L"#2F9DE8");
    tab_gradient_mid = luling::json::ExtractString(json, L"tab_gradient_mid", L"");
    tab_gradient_end = luling::json::ExtractString(json, L"tab_gradient_end", L"#2BD9C8");
    sidebar_collapsed = luling::json::ExtractBool(json, L"sidebar_collapsed", false);
    folder_sort_mode = luling::json::ExtractInt(json, L"folder_sort_mode", 0);
    if (folder_sort_mode < 0 || folder_sort_mode > 2) folder_sort_mode = 0;
    details_columns = ui::NormalizeDetailsColumns(static_cast<uint32_t>(luling::json::ExtractInt(
        json, L"details_columns", static_cast<int>(ui::kDetailsColumnsDefault))));
    startup_open = luling::json::ExtractInt(json, L"startup_open", 0) == 1 ? 1 : 0;
    new_tab_open = luling::json::ExtractInt(json, L"new_tab_open", 0) == 1 ? 1 : 0;
    close_window_with_last_tab = luling::json::ExtractBool(json, L"close_window_with_last_tab", false);
    single_window = luling::json::ExtractBool(json, L"single_window", false);
    confirm_recycle_delete = luling::json::ExtractBool(json, L"confirm_recycle_delete", false);
    start_in_tray = luling::json::ExtractBool(json, L"start_in_tray", false);
    home_folder = luling::json::ExtractString(json, L"home_folder");
    text_render = luling::json::ExtractInt(json, L"text_render", 0);
    if (text_render < 0 || text_render > 2) text_render = 0;
    ui_font_scale = NormalizeUiFontScale(luling::json::ExtractInt(json, L"ui_font_scale", 100));
    search_pinyin = luling::json::ExtractBool(json, L"search_pinyin", true);
    global_search_enabled = luling::json::ExtractBool(json, L"global_search_enabled", false);
    const int modifiers = luling::json::ExtractInt(json, L"global_search_modifiers", 1);
    const int key = luling::json::ExtractInt(json, L"global_search_key", 32);
    global_search_modifiers = modifiers > 0 && modifiers <= 15 ? static_cast<uint32_t>(modifiers) : 1;
    global_search_key = key > 0 && key <= 254 ? static_cast<uint32_t>(key) : 32;
    show_hidden_files = luling::json::ExtractBool(json, L"show_hidden_files", false);
    show_protected_os_files = luling::json::ExtractBool(json, L"show_protected_os_files", false);
    // Files from before blank_click_action carry only the on/off flag (= back).
    blank_click_action = NormalizeBlankClickAction(luling::json::ExtractInt(json, L"blank_click_action",
        luling::json::ExtractBool(json, L"blank_click_go_back", false) ? kBlankClickBack : kBlankClickOff));
    collision_policy = std::clamp(luling::json::ExtractInt(json, L"collision_policy", 0), 0, 2);
    single_click_open = luling::json::ExtractBool(json, L"single_click_open", false);
    list_checkboxes = luling::json::ExtractBool(json, L"list_checkboxes", false);
    show_hidden_shares = luling::json::ExtractBool(json, L"show_hidden_shares", false);
    explorer_fallback = luling::json::ExtractBool(json, L"explorer_fallback", true);
    mtime_style = std::clamp(luling::json::ExtractInt(json, L"mtime_style", 0), 0, 3);
    mtime_days = luling::json::ExtractInt(json, L"mtime_days", 7);
    if (mtime_days != 1 && mtime_days != 3 && mtime_days != 7 && mtime_days != 30) mtime_days = 7;
    mtime_palette = std::clamp(luling::json::ExtractInt(json, L"mtime_palette", 0), 0, 6);
    mtime_custom_rgb = luling::json::ExtractString(json, L"mtime_custom_rgb");
    {
        uint32_t parsed = 0;
        if (mtime_custom_rgb.empty() || !ParseAccentRgb(mtime_custom_rgb, parsed))
            mtime_custom_rgb.clear();
    }
    mtime_dim_old = luling::json::ExtractBool(json, L"mtime_dim_old", true);
    mtime_bold_today = luling::json::ExtractBool(json, L"mtime_bold_today", false);
    mtime_in_icons = luling::json::ExtractBool(json, L"mtime_in_icons", true);
    mtime_folders = luling::json::ExtractBool(json, L"mtime_folders", false);
    mtime_flash = luling::json::ExtractBool(json, L"mtime_flash", true);
    cloud_status = luling::json::ExtractBool(json, L"cloud_status", true);
    sticky_parent = luling::json::ExtractBool(json, L"sticky_parent", true);
    tree_view = luling::json::ExtractBool(json, L"tree_view", true);
    favorites_bar = luling::json::ExtractBool(json, L"favorites_bar", false);
    svn_status = luling::json::ExtractBool(json, L"svn_status", false);
    change_tracking_enabled = luling::json::ExtractBool(json, L"change_tracking_enabled", false);
    change_tracking_days = luling::json::ExtractInt(json, L"change_tracking_days", 7);
    if (change_tracking_days != 1 && change_tracking_days != 3 && change_tracking_days != 7)
        change_tracking_days = 7;
    theme_mode = luling::json::ExtractInt(json, L"theme_mode", -1);
    if (theme_mode < -1 || theme_mode > 2) theme_mode = -1;
    language = luling::json::ExtractString(json, L"language", L"system");
    if (language != L"system" && language != L"zh-CN" && language != L"zh-TW" &&
        language != L"en-US")
        language = L"system";
    window_effect = luling::json::ExtractString(json, L"window_effect", L"mica-alt");
    if (window_effect == L"dwm-blur") window_effect = L"acrylic-material";
    else if (window_effect.empty()) window_effect = L"mica-alt";
    background_image = luling::json::ExtractString(json, L"background_image");
    row_height = luling::json::ExtractInt(json, L"row_height", 34);
    sidebar_width = luling::json::ExtractInt(json, L"sidebar_width", 224);
    // The stored value is the user's intent; the window caps it while drawing.
    if (sidebar_width < static_cast<int>(ui::kSidebarMinWidthDip) ||
        sidebar_width > static_cast<int>(ui::kPanelWidthMaxDip)) sidebar_width = 224;
    address_search_current = luling::json::ExtractInt(json, L"address_search_current", 0) != 0;
    address_search_content = luling::json::ExtractInt(json, L"address_search_content", 0) != 0;
    if (row_height < 24 || row_height > 48) row_height = 34;
    tray_icon_size = luling::json::ExtractInt(json, L"tray_icon_size", 48);
    staging_tray = luling::json::ExtractBool(json, L"staging_tray", false);
    show_hints = luling::json::ExtractBool(json, L"show_hints", true);
    auto_check_updates = luling::json::ExtractBool(json, L"auto_check_updates", true);
    const int seen = luling::json::ExtractInt(json, L"tips_seen", 0);
    tips_seen = seen > 0 ? static_cast<uint32_t>(seen) : 0u;
    preview_trigger = NormalizePreviewTrigger(luling::json::ExtractInt(json, L"preview_trigger", 0));
    hover_preview_delay_ms = NormalizeHoverPreviewDelay(luling::json::ExtractInt(json, L"hover_preview_delay_ms", 500));
    hover_card_size = NormalizeHoverCardSize(luling::json::ExtractInt(json, L"hover_card_size", 1));
    const int tb_primary = luling::json::ExtractInt(json, L"toolbar_new_primary", 0);
    toolbar_new_primary = tb_primary >= 0 && tb_primary <= 2 ? tb_primary : 0;
    toolbar_last_new = luling::json::ExtractInt(json, L"toolbar_last_new", 0) == 1 ? 1 : 0;
    const int tb_pins = luling::json::ExtractInt(json, L"toolbar_pins", 0);
    toolbar_pins = tb_pins > 0 ? static_cast<uint32_t>(tb_pins) & 0x3FFFu : 0u;
    toolbar_apps.clear();
    for (auto& app : luling::json::ExtractStringArray(json, L"toolbar_apps")) {
        if (app.empty() || toolbar_apps.size() >= 8) continue;
        bool pinned = false;
        for (const auto& kept : toolbar_apps) pinned = pinned || _wcsicmp(kept.c_str(), app.c_str()) == 0;
        if (!pinned) toolbar_apps.push_back(std::move(app));
    }
    if (tray_icon_size < 32 || tray_icon_size > 64) tray_icon_size = 48;
    {
        // Continuous values; migrate the former 0/1/2 levels when absent.
        static constexpr int kLookLevels[] = {25, 50, 75};
        static constexpr int kBlurLevels[] = {0, 14, 28};
        int legacy = luling::json::ExtractInt(json, L"wallpaper_look", 1);
        if (legacy < 0 || legacy > 2) legacy = 1;
        wallpaper_look = luling::json::ExtractInt(json, L"panel_transparency", kLookLevels[legacy]);
        if (wallpaper_look < 0 || wallpaper_look > 90) wallpaper_look = kLookLevels[legacy];
        legacy = luling::json::ExtractInt(json, L"wallpaper_blur", 1);
        if (legacy < 0 || legacy > 2) legacy = 1;
        wallpaper_blur = luling::json::ExtractInt(json, L"wallpaper_blur_px", kBlurLevels[legacy]);
        if (wallpaper_blur < 0 || wallpaper_blur > 40) wallpaper_blur = kBlurLevels[legacy];
    }
    accent_rgb = luling::json::ExtractString(json, L"accent_rgb");
    accent_follow_system = luling::json::ExtractInt(json, L"accent_follow_system", 0) != 0;
    accent_h = std::clamp(luling::json::ExtractInt(json, L"accent_h", 206), 0, 359);
    accent_s = std::clamp(luling::json::ExtractInt(json, L"accent_s", 100), 0, 100);
    accent_l = std::clamp(luling::json::ExtractInt(json, L"accent_l", 38), 0, 100);
    text_color = luling::json::ExtractInt(json, L"text_color", -1);
    if (text_color < 0 || text_color > 0xFFFFFF) text_color = -1;
    text_color_secondary = luling::json::ExtractInt(json, L"text_color_secondary", -1);
    if (text_color_secondary < 0 || text_color_secondary > 0xFFFFFF) text_color_secondary = -1;
    uint32_t accent_parsed = 0;
    if (!accent_rgb.empty() && ParseAccentRgb(accent_rgb, accent_parsed)) {
        wchar_t hex[8]{};
        swprintf_s(hex, L"%06X", accent_parsed);
        accent_rgb = hex;
        luling::hsl::HslFromRgb(accent_parsed, accent_h, accent_s, accent_l);
    } else {
        accent_rgb.clear();
    }
    custom_tag_colors.clear();
    for (const std::wstring& entry :
         luling::json::ExtractStringArray(json, L"custom_tag_colors")) {
        const wchar_t* text = entry.c_str();
        if (*text == L'#') ++text;
        wchar_t* end = nullptr;
        const unsigned long v = wcstoul(text, &end, 16);
        if (end && *end == L'\0' && v <= 0xFFFFFFul && wcslen(text) == 6)
            custom_tag_colors.push_back(static_cast<uint32_t>(v));
    }
    shortcut_bindings.clear();
    for (const std::wstring& entry : luling::json::ExtractStringArray(json, L"shortcuts")) {
        wchar_t* end = nullptr;
        const unsigned long v = wcstoul(entry.c_str(), &end, 10);
        if (end && end != entry.c_str() && *end == L'\0' && v <= 0xFFFFFFul)
            shortcut_bindings.push_back(static_cast<uint32_t>(v));
    }
    duplicate_scan_scope = luling::json::ExtractInt(json, L"duplicate_scan_scope", 0);
    if (duplicate_scan_scope < 0 || duplicate_scan_scope > 2) duplicate_scan_scope = 0;
    duplicate_scan_folder = luling::json::ExtractString(json, L"duplicate_scan_folder");
    duplicate_scan_drive = luling::json::ExtractString(json, L"duplicate_scan_drive");
    last_seen_version = luling::json::ExtractString(json, L"last_seen_version");
    tray_dests = luling::json::ExtractString(json, L"tray_dests");
    return true;
}

bool AppPrefs::StoreBackgroundImage(const std::wstring& source_path) {
    if (source_path.empty()) return false;
    const std::wstring dir = GetLulingDataDir();
    if (dir.empty() || load_failed) return false;
    const wchar_t* ext = PathFindExtensionW(source_path.c_str());
    wchar_t temporary[MAX_PATH]{};
    if (!GetTempFileNameW(dir.c_str(), L"pwp", 0, temporary)) return false;
    const std::wstring staged = temporary;
    const std::wstring dest = staged + ((ext && ext[0]) ? ext : L".img");
    if (!CopyFileW(source_path.c_str(), staged.c_str(), FALSE) ||
        !MoveFileExW(staged.c_str(), dest.c_str(), MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(staged.c_str());
        return false;
    }
    const std::wstring previous = background_image;
    background_image = dest;
    if (!Save()) {
        background_image = previous;
        DeleteFileW(dest.c_str());
        return false;
    }
    if (IsStoredWallpaper(previous, dir)) DeleteFileW(previous.c_str());
    return true;
}

void AppPrefs::ClearBackgroundImage() {
    const std::wstring dir = GetLulingDataDir();
    if (IsStoredWallpaper(background_image, dir)) DeleteFileW(background_image.c_str());
    background_image.clear();
}

namespace {
// The HKCU Run command for Luling, or empty when there is none.
std::wstring ReadRunCommand() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return {};
    wchar_t value[1024] = {};
    DWORD bytes = sizeof(value) - sizeof(wchar_t);
    DWORD type = 0;
    const LONG st = RegQueryValueExW(key, kRunValue, nullptr, &type,
                                     reinterpret_cast<LPBYTE>(value), &bytes);
    RegCloseKey(key);
    if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return {};
    return value;
}
} // namespace

bool AppPrefs::ReadLaunchOnStartup() const {
    return !ReadRunCommand().empty();
}

bool AppPrefs::ApplyLaunchOnStartup(bool on) {
    launch_on_startup = on;
    if (!persist) return true;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return false;
    LONG st = ERROR_SUCCESS;
    if (on) {
        const std::wstring exe = ExePath();
        if (exe.empty()) { RegCloseKey(key); return false; }
        // --startup tells a sign-in launch apart (start_in_tray).
        const std::wstring cmd = StartupCommandLine(exe);
        st = RegSetValueExW(key, kRunValue, 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(cmd.c_str()),
                            static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        st = RegDeleteValueW(key, kRunValue);
        if (st == ERROR_FILE_NOT_FOUND) st = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    return st == ERROR_SUCCESS;
}

std::wstring FolderOpenCommandLine(const std::wstring& exe) {
    if (exe.empty()) return {};
    return L"\"" + exe + L"\" \"%1\"";
}

bool FolderOpenCommandIsOurs(const std::wstring& command, const std::wstring& exe) {
    return ShellCommandTargetsExecutable(command, exe);
}

bool AppPrefs::ReadFolderOpen() const {
    return ReadShellIntegration(ShellIntegrationKind::Folders, ExePath());
}

bool AppPrefs::ReadIntegrationResidual() const {
    const std::wstring exe = ExePath();
    return HasLegacyShellIntegrationResidue() ||
           HasShellIntegrationOwnership(ShellIntegrationKind::Folders, exe) ||
           HasShellIntegrationOwnership(ShellIntegrationKind::WinE, exe) ||
           HasShellIntegrationOwnership(ShellIntegrationKind::ThisPc, exe);
}

bool AppPrefs::ReadIntegrationIncomplete() const {
    if (HasLegacyShellIntegrationResidue()) return true;
    const std::wstring exe = ExePath();
    for (const auto kind : {ShellIntegrationKind::Folders, ShellIntegrationKind::WinE, ShellIntegrationKind::ThisPc})
        if (HasShellIntegrationOwnership(kind, exe) && !ReadShellIntegration(kind, exe)) return true;
    return false;
}

bool AppPrefs::ApplyFolderOpen(bool on) {
    if (!persist) { open_folders_in_luling = on; return true; }
    const bool ok = ApplyShellIntegration(ShellIntegrationKind::Folders, ExePath(), on);
    open_folders_in_luling = ReadFolderOpen();
    integration_residual = ReadIntegrationResidual();
    integration_incomplete = ReadIntegrationIncomplete();
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return ok && open_folders_in_luling == on;
}

bool AppPrefs::ReadWinE() const {
    return ReadShellIntegration(ShellIntegrationKind::WinE, ExePath());
}

bool AppPrefs::ApplyWinE(bool on) {
    if (!persist) { take_over_win_e = on; return true; }
    const bool ok = ApplyShellIntegration(ShellIntegrationKind::WinE, ExePath(), on);
    take_over_win_e = ReadWinE();
    integration_residual = ReadIntegrationResidual();
    integration_incomplete = ReadIntegrationIncomplete();
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return ok && take_over_win_e == on;
}
int MenuRowHeightDip(int list_row_height) noexcept {
    return std::clamp(list_row_height + 2, 28, 40);
}
int NormalizeUiFontScale(int percent) noexcept {
    return percent == 90 || percent == 112 || percent == 125 ? percent : 100;
}
int EffectiveRowHeightDip(int list_row_height, int ui_font_scale) noexcept {
    const int scale = NormalizeUiFontScale(ui_font_scale);
    // 28 DIPs is the compact row that still fits 100% text; grow it with the font.
    const int minimum = scale > 100 ? (28 * scale + 99) / 100 : 0;
    return std::max(list_row_height, minimum);
}

bool ParseAccentRgb(const std::wstring& text, uint32_t& rgb) noexcept {
    const wchar_t* p = text.c_str();
    if (!p || !*p) return false;
    if (*p == L'#') ++p;
    if (wcslen(p) != 6) return false;
    for (int i = 0; i < 6; ++i) {
        if (!iswxdigit(p[i])) return false;
    }
    wchar_t* end = nullptr;
    const unsigned long v = wcstoul(p, &end, 16);
    if (!end || *end != L'\0' || v > 0xFFFFFFul) return false;
    rgb = static_cast<uint32_t>(v);
    return true;
}

void AppPrefs::MigrateIntegration() {
    if (integration_configured) return;
    // Legacy registrations can still own an entry without satisfying the new
    // complete-value checks. Preserve that selected scope for repair.
    const std::wstring exe = integration_residual ? ExePath() : std::wstring();
    const bool folders = open_folders_in_luling || (integration_residual &&
        HasShellIntegrationOwnership(ShellIntegrationKind::Folders, exe));
    const bool win_e = take_over_win_e || (integration_residual &&
        HasShellIntegrationOwnership(ShellIntegrationKind::WinE, exe));
    const bool this_pc = take_over_this_pc || (integration_residual &&
        HasShellIntegrationOwnership(ShellIntegrationKind::ThisPc, exe));
    const bool registered = folders || win_e || this_pc;
    integration_enabled = registered || take_over_explorer_windows;
    if (registered || take_over_explorer_windows) {
        integration_folders = folders;
        integration_win_e = win_e;
        integration_this_pc = this_pc;
    }
    integration_configured = true;
}

void AppPrefs::RepairDriftedShellIntegration() {
    if (!persist || !integration_enabled) return;
    const std::wstring exe = ExePath();
    if (exe.empty()) return;
    bool folders = false, win_e = false, this_pc = false;
    bool changed = false;
    // Only a missing command or one that still names this executable may be
    // taken back; a verb another program registered stays with that program and
    // keeps surfacing as drift for the settings repair action.
    if (integration_folders && !open_folders_in_luling &&
        ShellIntegrationCommandOwnedOrAbsent(ShellIntegrationKind::Folders, exe)) {
        folders = ApplyFolderOpen(true);
        changed = true;
    }
    if (integration_win_e && !take_over_win_e &&
        ShellIntegrationCommandOwnedOrAbsent(ShellIntegrationKind::WinE, exe)) {
        win_e = ApplyWinE(true);
        changed = true;
    }
    if (integration_this_pc && !take_over_this_pc &&
        ShellIntegrationCommandOwnedOrAbsent(ShellIntegrationKind::ThisPc, exe)) {
        this_pc = ApplyThisPcOpen(*this, true);
        changed = true;
    }
    if (!changed) return;
    luling::diagnostics::runtime::Event("shell_integration_autorepair", {
        {"folders", folders ? 1u : 0u},
        {"win_e", win_e ? 1u : 0u},
        {"this_pc", this_pc ? 1u : 0u},
        {"open_folders", open_folders_in_luling ? 1u : 0u},
        {"take_over_win_e", take_over_win_e ? 1u : 0u},
        {"take_over_this_pc", take_over_this_pc ? 1u : 0u},
    });
}

bool AppPrefs::Load() {
    if (persist && HasLegacyShellIntegrationResidue()) {
        const bool repaired = RepairLegacyShellIntegrationResidue();
        luling::diagnostics::runtime::Event("shell_integration_legacy_repair", {{"success", repaired ? 1u : 0u}});
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    }
    const std::wstring dir = GetLulingDataDir();
    if (dir.empty()) {
        launch_on_startup = ReadLaunchOnStartup();
        open_folders_in_luling = ReadFolderOpen();
        take_over_win_e = ReadWinE();
        take_over_this_pc = ReadThisPcOpen(ExePath());
        integration_residual = ReadIntegrationResidual();
        integration_incomplete = ReadIntegrationIncomplete();
        MigrateIntegration();
        RepairDriftedShellIntegration();
        return false;
    }
    std::wstring json;
    const std::wstring file = dir + L"\\app.json";
    const DWORD attributes = GetFileAttributesW(file.c_str());
    const DWORD attribute_error = attributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
    const bool missing = attributes == INVALID_FILE_ATTRIBUTES &&
        (attribute_error == ERROR_FILE_NOT_FOUND || attribute_error == ERROR_PATH_NOT_FOUND);
    if (!missing && (!ReadUtf8File(file, json) || !FromJson(json))) {
        load_failed = true;
        return false;
    }
    load_failed = false;
    had_file = !missing;
    launch_on_startup = ReadLaunchOnStartup();
    open_folders_in_luling = ReadFolderOpen();
    // Older builds registered the Win+E verb without --new-window; without it
    // Win+E would now activate the open window instead of opening another.
    if (persist) {
        std::wstring win_e_command;
        if (ReadShellIntegrationCommand(ShellIntegrationKind::WinE, win_e_command) &&
            win_e_command.find(L"--new-window") == std::wstring::npos &&
            ShellCommandTargetsExecutable(win_e_command, ExePath()))
            ApplyShellIntegration(ShellIntegrationKind::WinE, ExePath(), true);
    }
    take_over_win_e = ReadWinE();
    // Older builds registered the Run command without --startup.
    if (persist && launch_on_startup && StartupCommandNeedsRepair(ReadRunCommand(), ExePath()))
        ApplyLaunchOnStartup(true);
    take_over_this_pc = ReadThisPcOpen(ExePath());
    integration_residual = ReadIntegrationResidual();
    integration_incomplete = ReadIntegrationIncomplete();
    MigrateIntegration();
    RepairDriftedShellIntegration();
    // Folder integration implies the Explorer-window takeover for installs
    // that never touched the experimental row: programs that launch
    // explorer.exe directly then open in Luling as well.
    if (!take_over_explorer_windows_set && integration_enabled && open_folders_in_luling)
        take_over_explorer_windows = true;
    return true;
}

bool AppPrefs::Save() const {
    if (!persist) return true;
    if (load_failed) return false;
    const std::wstring dir = GetLulingDataDir();
    if (dir.empty()) return false;
    return WriteUtf8FileAtomic(dir + L"\\app.json", ToJson());
}

} // namespace luling::app
