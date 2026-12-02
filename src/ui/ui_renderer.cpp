// ui_renderer.cpp — Chrome orchestration (title, toolbar, status, render).
#include "legacy_icons.h"
#include "ui_renderer.h"
#include "command_icons.h"
#include "pane_header_icons.h"
#include "toolbar_layout.h"
#include "ui_renderer_internal.h"
#include "plugin_preview.h"
#include "../common/localization.h"
#include "../common/display_path.h"
#include "../fs/shell_namespace.h"
#include "tab_shape.h"
#include "bloom_accent_picker.h"
#include "typography.h"
#include "../app/resource.h"
#include "../app/places.h"
#include "../app/lunar_calendar.h"
#include "../common/text_format.h"
#include <windowsx.h>
#include <d2d1effects.h>
#include <shlwapi.h>
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <string_view>

namespace luling::ui {
MainRenderer::MainRenderer() = default;

void MainRenderer::SetCompositor(Compositor* comp) {
    paneHeaderStroke_.reset();
    link_arrow_geometry_.reset();
    tray_shadows_.clear();
    ClearTextWidthCache();
    sized_icon_formats_.clear();
    empty_state_svg_.reset();
    no_selection_svg_.reset();
    recent_empty_svg_.reset();
    starred_empty_svg_.reset();
    exclude_empty_svg_.reset();
    fluent_svgs_.clear();
    fluent_svg_failed_.clear();
    empty_state_svg_dc_.reset();
    compositor_ = comp;
    material_.SetCompositor(comp);
    painter_.SetCompositor(comp);
    // This renderer owns its grid cache (not the shared RenderCaches), so it
    // has to configure the parallel decode lanes itself. Without this the
    // cache ran one host, one request at a time.
    thumbnail_cache_.SetParallelism(0);
    if (!comp) {
        icon_cache_.Reset();
        open_with_icons_.Reset();
        thumbnail_cache_.Reset();
        folder_thumbnail_cache_.Reset();
        details_cache_.Reset();
        hover_cache_.Reset();
        preview_handler_.Reset();
        preview_mono_format_.reset();
    }
    else {
        icon_cache_.SetDeviceContext(comp->Dc());
        open_with_icons_.SetDeviceContext(comp->Dc());
        thumbnail_cache_.SetDeviceContext(comp->Dc());
        folder_thumbnail_cache_.SetDeviceContext(comp->Dc());
        details_cache_.SetDeviceContext(comp->Dc());
        PluginPreview::Instance().SetDeviceContext(comp->Dc());
        hover_cache_.SetDeviceContext(comp->Dc());
    }
}

void MainRenderer::InvalidateTypography() {
    ClearTextWidthCache();
    cell_text_widths_.clear();
    auto_widths_scale_ = -1.0f;
    sized_icon_formats_.clear();
    preview_mono_format_.reset();
    painter_.InvalidateTypography();
}
void MainRenderer::SetIconNotifyWindow(HWND hwnd) {
    notify_hwnd_ = hwnd;
    icon_cache_.SetNotifyWindow(hwnd);
    open_with_icons_.SetNotifyWindow(hwnd);
    thumbnail_cache_.SetNotifyWindow(hwnd);
    folder_thumbnail_cache_.SetNotifyWindow(hwnd);
    details_cache_.SetNotifyWindow(hwnd);
    hover_cache_.SetNotifyWindow(hwnd);
    preview_handler_.SetNotifyWindow(hwnd);
}

void MainRenderer::SetScale(float scale) {
    if (scale_ != scale) {
        tray_shadows_.clear();
        preview_mono_format_.reset();
        sized_icon_formats_.clear();
        ClearTextWidthCache();
    }
    scale_ = scale;
    title_bar_height_ = (embedded_ ? embedded_top_dip_ : kTitleBarHeight) * scale;
    RefreshToolbarHeight();
    status_height_ = (embedded_ ? embedded_bottom_dip_ : 28.0f) * scale;
    sidebar_width_ = sidebar_width_dip_ * scale;
    pane_header_height_ = 40.0f * scale;
    column_header_height_ = 32.0f * scale;
    row_height_ = row_height_dip_ * scale;
    margin_ = 4.0f * scale;
    control_gap_ = 4.0f * scale;
    painter_.SetScale(scale);
    icon_cache_.SetScale(scale);
}

void MainRenderer::SetEmbedded(float top_dip, float bottom_dip) {
    embedded_ = true;
    vertical_tabs_ = false;
    embedded_top_dip_ = top_dip;
    embedded_bottom_dip_ = bottom_dip;
    SetDetailsPanelVisible(false);
    SetScale(scale_);
}

float MainRenderer::EffectiveSidebarWidth(float window_width) const {
    const float ai = AiDockWidth(window_width);
    const float window_dip = window_width / scale_;
    const float rail = kSidebarRailWidthDip * scale_;
    if (window_dip < kSidebarRailWindowDip || collapse_value_ >= 1.0f) return rail + ai;
    const float full = SidebarFullWidth(window_width);
    return (collapse_value_ <= 0.0f ? full : full + (rail - full) * collapse_value_) + ai;
}

float MainRenderer::AiDockWidth(float window_width) const {
    return ai_panel_.DockWidth(window_width, kSidebarRailWidthDip * scale_, scale_);
}

D2D1_RECT_F MainRenderer::AiColumnRect(float w, float h) const {
    const float ai = AiDockWidth(w);
    const float left = EffectiveSidebarWidth(w) - ai;
    return D2D1::RectF(left, title_bar_height_, left + ai, h - status_height_);
}

D2D1_RECT_F MainRenderer::AiFloatingArea(float w, float h) const {
    return D2D1::RectF(0.0f, title_bar_height_, w, h - status_height_);
}

void MainRenderer::SetAiPanel(bool open, AiPanelMode mode, bool animate) {
    ai_panel_.SetState(open, mode, animate);
}

void MainRenderer::SetSidebarCollapsed(bool on, bool animate) {
    if (on == sidebar_collapsed_) return;
    sidebar_collapsed_ = on;
    if (on) sidebar_peek_ = false;
    if (animate && motion::SystemAnimationsEnabled()) {
        collapse_from_ = collapse_value_;
        collapse_start_ = motion::NowMs();
        collapse_anim_ = true;
    } else {
        collapse_anim_ = false;
        collapse_value_ = on ? 1.0f : 0.0f;
    }
}

float MainRenderer::SidebarFullWidth(float window_width) const {
    const float window_dip = window_width / scale_;
    const bool details_open = details_visible_ && window_dip >= kDetailsVisibleWindowDip;
    const float max_dip = MaxSidebarWidthDip(window_dip, details_width_, details_open,
                                             2.0f * margin_ / scale_);
    return (std::min)(sidebar_width_dip_, max_dip) * scale_;
}

// The preferred width is only capped while drawing, so narrowing the window pushes
// the panel back temporarily and widening it restores what the user dragged.
float MainRenderer::DetailsPanelWidth(float window_w) const {
    const float window_dip = window_w / scale_;
    if (!details_visible_ || window_dip < kDetailsVisibleWindowDip) return 0.0f;
    const float max_dip = MaxDetailsWidthDip(window_dip, sidebar_width_dip_,
                                             (window_dip < kSidebarRailWindowDip || sidebar_collapsed_),
                                             2.0f * margin_ / scale_);
    return (std::min)(details_width_, max_dip) * scale_ + margin_;
}

float MainRenderer::SidebarMaxWidthDip(float window_w) const {
    const float window_dip = window_w / scale_;
    const bool details_open = details_visible_ && window_dip >= kDetailsVisibleWindowDip;
    return MaxSidebarWidthDip(window_dip, details_width_, details_open, 2.0f * margin_ / scale_);
}

float MainRenderer::DetailsMaxWidthDip(float window_w) const {
    const float window_dip = window_w / scale_;
    return MaxDetailsWidthDip(window_dip, sidebar_width_dip_,
                              (window_dip < kSidebarRailWindowDip || sidebar_collapsed_), 2.0f * margin_ / scale_);
}

D2D1_RECT_F MainRenderer::ContentRect(float w, float h) const {
    float left = EffectiveSidebarWidth(w) + margin_;
    float top = title_bar_height_ + toolbar_height_ + margin_;
    float bottom = h - status_height_ - margin_;
    return D2D1::RectF(left, top, w - margin_ - DetailsPanelWidth(w) - ai_width_px_, bottom);
}
D2D1_RECT_F MainRenderer::TitleBarRect(float w) const {
    return D2D1::RectF(0, 0, w, title_bar_height_);
}

namespace {
// Width of a toolbar command (icon + label [+ chevron]) sized to its label, so
// Sort, Filter and Group keep even spacing and each chevron sits 4 DIP after its
// text. Layout is queried many times per frame (paint, hit tests): small cache.
float ToolbarCommandWidth(const fluent::Painter& painter, IDWriteTextFormat* format,
                          l10n::StringId id, const wchar_t* glyph, bool drop_down,
                          float scale, float fallback_dip) {
    struct Entry { int id = -1; float scale = 0.0f, font = 0.0f; const void* format = nullptr;
                   std::wstring text; float width = 0.0f; };
    thread_local Entry cache[3];
    const std::wstring text(l10n::Get(id));
    const float font = format ? format->GetFontSize() : 0.0f;
    for (const Entry& e : cache)
        if (e.id == static_cast<int>(id) && e.scale == scale && e.font == font &&
            e.format == format && e.text == text)
            return e.width;
    const float bare = painter.MeasureButtonWidth(L"", glyph, drop_down);
    const float full = painter.MeasureButtonWidth(text, glyph, drop_down);
    // No text measurement available (no device yet): keep the fixed width.
    const float width = format && full > bare ? full : fallback_dip * scale;
    // One slot per button: reuse its slot, else the first free one.
    Entry* slot = &cache[2];
    for (Entry& e : cache)
        if (e.id == static_cast<int>(id) || e.id < 0) { slot = &e; break; }
    *slot = {static_cast<int>(id), scale, font, format, text, width};
    return width;
}
} // namespace

float MainRenderer::ToolbarGroupWidth(float w) const {
    if (toolbar_group_ < 0) return 0.0f;
    // Narrow windows: icon only, like Sort and Filter.
    if (w - EffectiveSidebarWidth(w) < 700.0f * scale_) return 32.0f * scale_;
    if (toolbar_group_ > 0) {
        // Icon 30 + label + 6 + clear button 28 DIP, so the x sits next to the
        // text instead of at the end of a fixed 212 DIP pill.
        IDWriteFactory2* factory = compositor_ ? compositor_->DwriteFactory() : nullptr;
        if (!factory) return 212.0f * scale_;
        const float label = std::ceil(MeasureTextWidth(factory, compositor_->TextFormat(), ToolbarGroupLabel()));
        return std::min(label + 64.0f * scale_, 212.0f * scale_);
    }
    return ToolbarCommandWidth(painter_, compositor_ ? compositor_->TextFormat() : nullptr,
                               l10n::StringId::ToolbarGroup, L"\xF168", true, scale_, 108.0f);
}

ToolbarLayout MainRenderer::ToolbarLayoutAt(float w, float create_width, float filter_expand) const {
    const float left = EffectiveSidebarWidth(w);
    const float group_width = ToolbarGroupWidth(w);
    IDWriteTextFormat* format = compositor_ ? compositor_->TextFormat() : nullptr;
    const float sort_width = ToolbarCommandWidth(painter_, format, l10n::StringId::ToolbarSort,
                                                 L"\xE8CB", true, scale_, 88.0f);
    const float filter_width = ToolbarCommandWidth(painter_, format, l10n::StringId::ToolbarFilter,
                                                   kIconFilter, false, scale_, 88.0f);
    const float selection_span = selection_count_ > 0 && !embedded_ && !pin_drop_mode_
        ? SelectionChipSpan(scale_, SelectionChipLabelWidth(w, selection_count_), selection_actions_) : 0.0f;
    ToolbarPinOptions pins;
    pins.app_from = pin_app_from_;
    pins.drop_mode = pin_drop_mode_ && !embedded_;
    pins.label_width = pins.drop_mode ? ToolbarPinLabelWidth() : 0.0f;
    if (!vertical_tabs_)
        return MakeToolbarLayout(w, scale_, title_bar_height_, margin_, create_width, left, filter_expand,
                                 search_min_dip_, group_width, sort_width, filter_width, pin_count_,
                                 selection_span, pins);
    // Command row directly under the title bar; address row centered in it,
    // stopping short of the settings button.
    ToolbarLayout out = MakeToolbarLayout(w, scale_, title_bar_height_ - 46.0f * scale_, margin_,
                                          create_width, left, filter_expand, 0.0f, group_width, sort_width,
                                          filter_width, pin_count_, selection_span, pins);
    const TitleChrome chrome = MakeTitleChrome(w, scale_, title_bar_height_);
    const float row_top = (title_bar_height_ - 36.0f * scale_) * 0.5f - 4.0f * scale_;
    const ToolbarLayout row = MakeToolbarLayout(chrome.settings_left - 4.0f * scale_, scale_, row_top,
                                                margin_, create_width, left, 0.0f, search_min_dip_);
    out.navigation = row.navigation;
    out.address = row.address;
    out.search = row.search;
    return out;
}

float MainRenderer::ToolbarPinLabelWidth() const {
    if (!pin_drop_mode_ || pin_drop_label_.empty() || !compositor_ || !compositor_->SmallFormat())
        return 0.0f;
    const float text = std::ceil(typography::MeasureLine(compositor_, compositor_->SmallFormat(), pin_drop_label_));
    return text + 42.0f * scale_;
}

std::wstring MainRenderer::NewButtonLabel() const {
    if (new_primary_ == 2) return l10n::Get(l10n::StringId::New);
    if (new_primary_ == 1 && new_last_text_) return l10n::Get(l10n::StringId::NewTextDocument);
    return l10n::Get(l10n::StringId::NewFolder);
}

const wchar_t* MainRenderer::NewButtonGlyph() const {
    if (new_primary_ == 2) return L"\xE710";                       // Add
    if (new_primary_ == 1 && new_last_text_) return L"\xE8A5";     // Document
    return L"\xE8F4";                                              // New folder
}

D2D1_RECT_F MainRenderer::SidebarToggleRect(float w) const {
    if (w / scale_ < kSidebarRailWindowDip) return {};
    const float size = 32.0f * scale_;
    const float top = (title_bar_height_ - size) * 0.5f;
    if (sidebar_collapsed_) {
        const float left = (kSidebarRailWidthDip * scale_ - size) * 0.5f;
        return D2D1::RectF(left, top, left + size, top + size);
    }
    // The docked assistant sits beside the sidebar, not inside it: the
    // collapse button stays at the sidebar's own edge.
    const float right = EffectiveSidebarWidth(w) - AiDockWidth(w) - 8.0f * scale_;
    return D2D1::RectF(right - size, top, right, top + size);
}

D2D1_RECT_F MainRenderer::WindowManagerRect(float w) const {
    // Same size and band as the settings/theme buttons, just left of the pill.
    const TitleChrome chrome = MakeTitleChrome(w, scale_, title_bar_height_);
    const float size = 32.0f * scale_;
    const float top = (title_bar_height_ - size) * 0.5f;
    const float left = chrome.group_left - 8.0f * scale_ - size;
    return D2D1::RectF(left, top, left + size, top + size);
}

MainRenderer::WindowIdentityGeometry MainRenderer::WindowIdentityLayout(const WindowViewModel& vm, float w) const {
    WindowIdentityGeometry g;
    if (!vm.window_identity || vm.window_identity_name.empty() || !compositor_) return g;
    const float left = 12.0f * scale_ + 24.0f * scale_ + 8.0f * scale_;
    const float limit = EffectiveSidebarWidth(w) - 12.0f * scale_;
    const D2D1_RECT_F toggle = SidebarToggleRect(w);
    const bool title_rail = sidebar_collapsed_;
    if (!(toggle.right > toggle.left && title_rail)) {
        const float text = MeasureLayoutText(compositor_, compositor_->DwriteFactory(),
                                             compositor_->HeaderFormat(), vm.window_identity_name);
        const float width = (std::min)(limit - left, 28.0f * scale_ + text);
        if (width >= 40.0f * scale_) {
            const float height = 28.0f * scale_;
            const float top = (title_bar_height_ - height) * 0.5f;
            g.hit = D2D1::RectF(left, top, left + width, top + height);
            g.dot_radius = 5.0f * scale_;
            g.dot = D2D1::Point2F(left + 6.0f * scale_ + g.dot_radius, top + height * 0.5f);
            return g;
        }
    }
    // Collapsed rail: only the dot, on the corner of the toggle.
    g.dot_radius = 4.0f * scale_;
    if (toggle.right > toggle.left) {
        g.dot = D2D1::Point2F(toggle.right - 3.0f * scale_, toggle.bottom - 3.0f * scale_);
    } else {
        g.dot = D2D1::Point2F(12.0f * scale_ + 22.0f * scale_, title_bar_height_ - 8.0f * scale_);
    }
    const float reach = g.dot_radius + 3.0f * scale_;
    g.hit = D2D1::RectF(g.dot.x - reach, g.dot.y - reach, g.dot.x + reach, g.dot.y + reach);
    return g;
}

D2D1_RECT_F MainRenderer::ToolbarRect(float w) const {
    return D2D1::RectF(EffectiveSidebarWidth(w), title_bar_height_, w, title_bar_height_ + toolbar_height_);
}

D2D1_RECT_F MainRenderer::AddressBarRect(float w) const {
    return ToolbarLayoutAt(w,NewButtonWidthPx(w-EffectiveSidebarWidth(w)<600*scale_)).address;
}
D2D1_RECT_F MainRenderer::SearchBarRect(float w) const {
    if (w-EffectiveSidebarWidth(w)<480*scale_) {
        const auto lay = ToolbarLayoutAt(w, NewButtonWidthPx(true));
        return D2D1::RectF(EffectiveSidebarWidth(w)+margin_, lay.address.top, lay.search.right, lay.address.bottom);
    }
    return ToolbarLayoutAt(w,NewButtonWidthPx(w-EffectiveSidebarWidth(w)<600*scale_)).search;
}
D2D1_RECT_F MainRenderer::NewCommandRect(float w) const {
    return ToolbarLayoutAt(w,NewButtonWidthPx(w-EffectiveSidebarWidth(w)<600*scale_)).create;
}
D2D1_RECT_F MainRenderer::SplitCommandRect(float w) const {
    return ToolbarLayoutAt(w,NewButtonWidthPx(w-EffectiveSidebarWidth(w)<600*scale_)).commands[5];
}
D2D1_RECT_F MainRenderer::NewArrowRect(float w) const {
    return NewArrowSegment(NewCommandRect(w), w - EffectiveSidebarWidth(w) < 600 * scale_);
}
// Split New button: the chevron segment is a fixed width at the right edge,
// centred on the chevron that Painter::DrawButton places 8 DIP from the edge.
D2D1_RECT_F MainRenderer::NewArrowSegment(const D2D1_RECT_F& create, bool compact) const {
    if (create.right <= create.left) return create;
    if (new_primary_ == 2) return create;   // menu-only New: the whole button opens the menu
    const float arrow = (compact ? 28.0f : 32.0f) * scale_;
    return D2D1::RectF(std::max(create.left, create.right - arrow), create.top, create.right, create.bottom);
}
float MainRenderer::NewButtonWidthPx(bool compact) const {
    // Compact: icon button + chevron segment at a fixed width, no text
    // measuring. The full button labels the action and adds a gap so the label
    // never runs into the segment divider.
    if (compact) return (kCommandIconButtonDip + 28.0f) * scale_;
    return painter_.MeasureButtonWidth(NewButtonLabel(), NewButtonGlyph(), true) + 12.0f * scale_;
}

ID2D1Bitmap* MainRenderer::AppIconBitmap(const common::MenuIconRef& pixels) {
    ID2D1DeviceContext* dc = compositor_ ? compositor_->Dc() : nullptr;
    if (!pixels || !pixels->Valid() || !dc) return nullptr;
    if (dc != app_icon_dc_) {   // new device: the old bitmaps belong to the lost one
        app_icon_bitmaps_.clear();
        app_icon_dc_ = dc;
    }
    for (const auto& entry : app_icon_bitmaps_)
        if (entry.pixels == pixels) return entry.bitmap.get();
    if (app_icon_bitmaps_.size() >= 32) app_icon_bitmaps_.clear();
    AppIconEntry entry;
    entry.pixels = pixels;
    const auto props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(dc->CreateBitmap(D2D1::SizeU(pixels->width, pixels->height), pixels->bgra.data(),
                                pixels->width * 4u, props, &entry.bitmap)))
        entry.bitmap.reset();  // remembered as missing: no retry every frame
    app_icon_bitmaps_.push_back(std::move(entry));
    return app_icon_bitmaps_.back().bitmap.get();
}

std::vector<BreadcrumbSegment> SplitBreadcrumb(const std::wstring& path) {
    std::vector<BreadcrumbSegment> out;
    std::wstring p = path;
    if (p.starts_with(L"\\\\?\\UNC\\")) p = L"\\\\" + p.substr(8);
    else if (p.starts_with(L"\\\\?\\")) p = p.substr(4);
    while (p.size() > 1 && p.back() == L'\\') p.pop_back();
    if (p.empty()) {
        // Empty path = This PC: a single segment that navigates to "".
        BreadcrumbSegment seg;
        seg.text = luling::l10n::Get(luling::l10n::StringId::ThisPc);
        seg.path = L"";
        out.push_back(seg);
        return out;
    }
    std::wstring luling_kind, luling_rest;
    if (luling::fs::IsShellPath(p)) {
        // Device namespace paths carry no readable segments; show the device
        // (or folder) name as one crumb that navigates to itself.
        BreadcrumbSegment seg;
        seg.path = path;
        seg.text = luling::fs::ShellDisplayName(p);
        if (seg.text.empty())
            seg.text = luling::l10n::Pick(L"便携设备", L"Portable device");
        out.push_back(seg);
        return out;
    }
    if (app::ParseLulingPath(p, &luling_kind, &luling_rest)) {
        if (luling_kind == L"recycle") {
            BreadcrumbSegment pc;
            pc.text = luling::l10n::Get(luling::l10n::StringId::ThisPc);
            pc.path = L"";
            out.push_back(pc);
            BreadcrumbSegment bin;
            bin.text = luling::l10n::Get(luling::l10n::StringId::RecycleBin);
            bin.path = L"luling:recycle";
            out.push_back(bin);
            return out;
        }
        BreadcrumbSegment seg;
        seg.path = path;
        if (luling_kind == L"search" || luling_kind == L"saved-search")
            seg.text = luling::l10n::Get(luling::l10n::StringId::Search);
        else if (luling_kind == L"starred")
            seg.text = luling::l10n::Get(luling::l10n::StringId::StarredItems);
        else if (luling_kind == L"recent")
            seg.text = luling::l10n::Get(luling::l10n::StringId::Recent);
        else if (luling_kind == L"settings")
            seg.text = luling::l10n::Get(luling::l10n::StringId::Settings);
        else if (luling_kind == L"tag")
            seg.text = luling_rest.empty()
                ? luling::l10n::Get(luling::l10n::StringId::Tag) : luling_rest;
        else
            seg.text = luling_kind;
        out.push_back(seg);
        return out;
    }

    std::wstring prefix; // full path of the segments emitted so far
    size_t i = 0;
    if (p.size() >= 2 && p[1] == L':') {
        // Explorer-style: drives live under This PC.
        BreadcrumbSegment pc;
        pc.text = luling::l10n::Get(luling::l10n::StringId::ThisPc);
        pc.path = L"";
        out.push_back(pc);
        // Drive root, e.g. "C:\": single segment with the drive icon text.
        prefix = p.substr(0, 2);
        BreadcrumbSegment seg;
        seg.text = prefix;
        seg.path = prefix + L"\\";
        out.push_back(seg);
        i = 2;
        while (i < p.size() && p[i] == L'\\') ++i;
        prefix += L"\\";
    } else if (p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\') {
        // UNC: split the root into a server segment and a share segment.
        auto s3 = p.find(L'\\', 2);           // after server
        std::wstring server = (s3 == std::wstring::npos) ? p.substr(2)
                                                         : p.substr(2, s3 - 2);
        BreadcrumbSegment srv;
        srv.text = server;
        srv.path = L"\\\\" + server;
        out.push_back(srv);
        prefix = srv.path;
        if (s3 == std::wstring::npos) {
            i = p.size();
        } else {
            auto s4 = p.find(L'\\', s3 + 1);  // after share
            std::wstring share = (s4 == std::wstring::npos) ? p.substr(s3 + 1)
                                                            : p.substr(s3 + 1, s4 - s3 - 1);
            if (!share.empty()) {
                BreadcrumbSegment seg;
                seg.text = share;
                seg.path = prefix + L"\\" + share;
                out.push_back(seg);
                prefix = seg.path;
            }
            i = (s4 == std::wstring::npos) ? p.size() : s4 + 1;
        }
    }
    while (i <= p.size() && i < p.size()) {
        auto sep = p.find(L'\\', i);
        std::wstring part = (sep == std::wstring::npos) ? p.substr(i)
                                                        : p.substr(i, sep - i);
        if (!part.empty()) {
            if (!prefix.empty() && prefix.back() != L'\\') prefix += L'\\';
            prefix += part;
            BreadcrumbSegment seg;
            seg.text = part;
            seg.path = prefix;
            out.push_back(seg);
        }
        if (sep == std::wstring::npos) break;
        i = sep + 1;
    }
    return out;
}

void MainRenderer::BreadcrumbLayout(const PaneViewModel& vm, float w,
                                    std::vector<BreadcrumbPlaced>& out) const {
    out.clear();
    auto segments = SplitBreadcrumb(vm.is_query_search && vm.has_search_origin ? vm.search_origin : vm.path);
    if (vm.is_query_search && vm.has_search_origin) {
        BreadcrumbSegment search;
        search.text = vm.search_crumb.empty() ? luling::l10n::Get(luling::l10n::StringId::Search) : vm.search_crumb;
        search.path = vm.path;
        segments.push_back(std::move(search));
    }
    if (segments.empty()) return;
    D2D1_RECT_F addr = AddressBarRect(w);
    const float segPad = 8.0f * scale_;
    const float chevronW = 14.0f * scale_;
    const float hint = 0.0f;
    const float avail = std::max(0.0f, addr.right - addr.left - 2 * margin_ - hint);

    IDWriteFactory2* dwrite = compositor_ ? compositor_->DwriteFactory() : nullptr;
    IDWriteTextFormat* fmt = compositor_ ? compositor_->AddressFormat() : nullptr;

    struct Measured { float w; };
    std::vector<float> widths(segments.size(), 0.0f);
    float total = 0.0f;
    for (size_t i = 0; i < segments.size(); ++i) {
        widths[i] = MeasureTextWidth(dwrite, fmt, segments[i].text) + segPad * 2;
        total += widths[i] + (i ? chevronW : 0.0f);
    }
    // Collapse leading segments until the rest fits (last segment always kept).
    size_t first = 0;
    while (total > avail && first + 1 < segments.size()) {
        total -= widths[first] + chevronW;
        ++first;
    }

    float x = addr.left + margin_;
    for (size_t i = first; i < segments.size(); ++i) {
        if (i > first) x += chevronW;
        BreadcrumbPlaced p;
        p.rc = D2D1::RectF(x, addr.top + 2 * scale_, x + widths[i], addr.bottom - 2 * scale_);
        p.text = segments[i].text;
        p.path = segments[i].path;
        out.push_back(p);
        x += widths[i];
    }
}
void MainRenderer::DrawTextRect(ID2D1DeviceContext* dc, IDWriteTextFormat* fmt,
    ID2D1SolidColorBrush* br, std::wstring_view text, float x, float y, float w, float h,
    D2D1_DRAW_TEXT_OPTIONS opts) {
    D2D1_RECT_F rc = typography::SnapVerticalBounds(D2D1::RectF(x, y, x + w, y + h));
    if (compositor_ && DrawLegacyIcon(dc, compositor_->DwriteFactory(), text, rc, br, fmt->GetFontSize())) return;
    if (!IsHighContrast() && compositor_ && br && compositor_->DrawLumaText(
            text, fmt, rc, br->GetColor(), text_background_, fmt->GetTextAlignment())) {
        return;
    }
    dc->DrawText(text.data(), (UINT32)text.size(), fmt, &rc, br, opts, DWRITE_MEASURING_MODE_NATURAL);
}
void MainRenderer::UpdateBrushes(const Theme& theme) {
    ID2D1DeviceContext* dc = compositor_->Dc();
    MakeBrush(dc, theme.bg, brBg_);
    MakeBrush(dc, theme.text, brText_);
    MakeBrush(dc, theme.text_secondary, brTextSecondary_);
    MakeBrush(dc, theme.text_disabled, brTextDisabled_);
    MakeBrush(dc, theme.fill_hover, brFillHover_);
    MakeBrush(dc, theme.fill_pressed, brFillPressed_);
    MakeBrush(dc, theme.fill_selected, brFillSelected_);
    MakeBrush(dc, theme.fill_input, brFillInput_);
    MakeBrush(dc, theme.stroke_card, brStrokeCard_);
    MakeBrush(dc, theme.stroke_divider, brStrokeDivider_);
    MakeBrush(dc, theme.accent, brAccent_);
    MakeBrush(dc, theme.accent_hover, brAccentHover_);
    MakeBrush(dc, theme.accent_text, brAccentText_);
    MakeBrush(dc, theme.danger, brDanger_);
    MakeBrush(dc, theme.danger_hover, brDangerHover_);
    MakeBrush(dc, theme.scrollbar_thumb, brScrollbar_);
    MakeBrush(dc, theme.icon_folder, brIconFolder_);
    MakeBrush(dc, theme.icon_file, brIconFile_);
    MakeBrush(dc, theme.fps_bg, brFpsBg_);
    MakeBrush(dc, theme.fps_text, brFpsText_);
}

void MainRenderer::DrawIconText(float x, float y, float w, float h,
    const std::wstring& glyph, const std::wstring& fallback,
    const D2D1_COLOR_F& color, float size_factor) {
    ID2D1DeviceContext* dc = compositor_->Dc();
    const auto command = command_icons::FromGlyph(glyph);
    if (command != command_icons::Icon::None) {
        if (!paneHeaderStroke_.get()) command_icons::CreateStrokeStyle(dc, &paneHeaderStroke_);
        MakeBrush(dc, color, brText_);
        auto bounds = command_icons::CenteredBounds(D2D1::RectF(x, y, x + w, y + h),
                                                     icon_box_dip_ * scale_ * size_factor);
        float width = command_icons::kStroke;
        if (icon_stroke_px_ > 0.0f) {
            // A fixed on-screen line weight at every icon size, so toolbar
            // glyphs do not thin out with the box.
            const float side = bounds.right - bounds.left;
            if (side > 0.0f) {
                const float px = side < 15.0f * scale_ ? icon_stroke_px_ * 0.86f : icon_stroke_px_;
                width = px * command_icons::kCanvas / side;
                bounds.left = std::round(bounds.left);
                bounds.top = std::round(bounds.top);
                bounds.right = bounds.left + side;
                bounds.bottom = bounds.top + side;
            }
        }
        const auto tone = icon_tones_ && !IsHighContrast() ? command_icons::ToneOf(command)
                                                           : command_icons::Tone::None;
        ID2D1Brush* accent = nullptr;
        if (tone != command_icons::Tone::None) {
            MakeBrush(dc, icon_tone_colors_[static_cast<size_t>(tone)], brIconTone_);
            accent = brIconTone_.get();
        }
        if (command_icons::DrawTwoTone(dc, brText_.get(), accent, paneHeaderStroke_.get(),
                                       command, bounds, 1.0f, width))
            return;
    }
    IDWriteTextFormat* iconFmt = compositor_->IconFormat();
    std::wstring txt = glyph;
    IDWriteTextFormat* fmt = iconFmt;
    if (!fmt) {
        fmt = compositor_->TextFormat();
        txt = fallback;
    }
    if (iconFmt && size_factor != 1.0f) {
        const int key = static_cast<int>(std::lround(size_factor * 1000.0f));
        auto cached = sized_icon_formats_.find(key);
        if (cached == sized_icon_formats_.end()) {
            ComPtr<IDWriteTextFormat> created;
            const float size = 16.0f * scale_ * size_factor;
            typography::CreateTextFormat(compositor_->DwriteFactory(),
                {typography::FontRole::Icon, size}, &created);
            if (created.get()) {
                created->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                created->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                cached = sized_icon_formats_.emplace(key, std::move(created)).first;
            }
        }
        if (cached != sized_icon_formats_.end()) fmt = cached->second.get();
    }
    MakeBrush(dc, color, brText_);
    DrawTextRect(dc, fmt, brText_.get(), txt, x, y, w, h);
}

void MainRenderer::DrawButton(const D2D1_RECT_F& rc, const Theme& theme, const D2D1_COLOR_F& bg,
    const std::wstring& glyph, const std::wstring& fallback,
    const D2D1_COLOR_F& fg, bool /*round_right*/, bool /*round_left*/, float size_factor) {
    ID2D1DeviceContext* dc = compositor_->Dc();
    if (bg.a > 0.0f) { // transparent = resting state; hover fill is drawn on interaction only
        MakeBrush(dc, bg, brFillHover_);
        float r = theme.radius_control * scale_;
        FillRoundedRect(dc, brFillHover_.get(), rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, r);
    }
    DrawIconText(rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, glyph, fallback, fg,
        size_factor);
}

void MainRenderer::Render(const WindowViewModel& vm, const D2D1_RECT_F& rect,
                          const Theme& theme) {
    if (!compositor_ || !compositor_->Dc()) return;
    ++motion_frame_;
    // What this frame asks for goes ahead of requests earlier frames dropped;
    // without this, off-screen requests kept their older rank and decoded first.
    thumbnail_cache_.AdvanceFrame();
    folder_thumbnail_cache_.BeginFrame();
    struct FolderFrameScope {
        FolderThumbnailCache& cache;
        ~FolderFrameScope() { cache.EndFrame(); }
    } folder_frame{folder_thumbnail_cache_};
    // One timestamp per frame: every glide and the sidebar width agree.
    motion_now_ = motion::NowMs();
    ai_panel_.Tick(motion_now_);
    list_loading_active_ = false;
    folder_size_anim_active_ = false;
    if (collapse_anim_) {
        // Sampled once per frame so every layout query agrees on the width.
        const float t = static_cast<float>(motion_now_ - collapse_start_) / kSidebarCollapseMs;
        const float target = sidebar_collapsed_ ? 1.0f : 0.0f;
        if (t >= 1.0f) {
            collapse_value_ = target;
            collapse_anim_ = false;
        } else {
            collapse_value_ = collapse_from_ + (target - collapse_from_) * motion::EaseOutCubic(t);
        }
    }
    ID2D1DeviceContext* dc = compositor_->Dc();
    icon_cache_.SetDeviceContext(compositor_->Dc());
    open_with_icons_.SetDeviceContext(compositor_->Dc());
    UpdateBrushes(theme);
    text_background_ = theme.bg;
    painter_.BeginFrame(theme, IsHighContrast());

    // None effect + selected image: the (optionally blurred) wallpaper covers
    // the window base; the title scrim, one shared sheet and the pane cards
    // stack over it with the opacities from ComputeLayerAlphas.
    const bool image_mode = vm.window_effect == WindowEffect::None &&
                            !vm.background_image.empty() && !IsHighContrast();
    bool backdrop_drawn = false;
    if (embedded_) {
        // The host window owns the backdrop; only the shared sheet is tinted.
    } else if (image_mode) {
        backdrop_drawn = material_.DrawSourceCover(dc, rect, vm.background_image,
                                                   WallpaperBlurDip(vm.wallpaper_blur) * scale_);
    } else {
        backdrop_drawn = material_.DrawBackdrop(
            dc, rect, vm.window_effect, vm.dark,
            (vm.window_effect == WindowEffect::None) ? std::wstring{} : vm.background_image);
    }
    const LayerAlphas layers = ComputeLayerAlphas(image_mode, backdrop_drawn,
        vm.backdrop_enabled, vm.dark, vm.wallpaper_look, vm.wallpaper_blur);
    if (!backdrop_drawn && !vm.backdrop_enabled) {
        // Lower pane opacity must reveal the theme canvas when no material or
        // wallpaper exists, instead of exposing an unpainted transparent base.
        MakeBrush(dc, theme.bg, brBg_);
        dc->FillRectangle(rect, brBg_.get());
    }
    sheet_alpha_ = layers.sheet;
    card_alpha_ = layers.card;
    auto tint_background = [&](D2D1_RECT_F bounds, D2D1_COLOR_F color, float alpha) {
        if (bounds.right <= bounds.left || bounds.bottom <= bounds.top || alpha <= 0) return;
        MakeBrush(dc, WithAlpha(color, alpha), brBg_);
        dc->FillRectangle(bounds, brBg_.get());
    };
    if (layers.title > 0.0f) {
        tint_background(rect, theme.surface_title, layers.title);
    }
    // One sheet below the title strip carries the toolbar, sidebar and status
    // bar; the active tab uses the same fill and meets it on a whole pixel so
    // translucent layers never double up into a seam.
    if (sheet_alpha_ > 0.0f) {
        const float sheetTop = std::round(title_bar_height_);
        tint_background({rect.left, sheetTop, rect.right, rect.bottom}, theme.surface_sheet, sheet_alpha_);
    }

    if (!embedded_) DrawTitleBar(vm, rect, theme);
    if (vm.settings_open) {
        // Settings cards are read, not watched: keep them more opaque than
        // the file pane even when the wallpaper shows strongly through it.
        const float saved_card_alpha = card_alpha_;
        card_alpha_ = (std::max)(card_alpha_, 0.60f);
        preview_handler_.Sync(notify_hwnd_, {}, L"", 0, 0, 0, 0, vm.dark,
                              theme.bg, theme.text, false);
        DrawSettings(vm, rect, theme);
        DrawStatusBar(vm, rect, theme);
        card_alpha_ = saved_card_alpha;
    } else {
        DrawToolbar(vm, rect, theme);
        const bool peek = SidebarPeekVisible(rect.right);
        if (!peek) DrawSidebar(vm, rect, theme);
        DrawPane(vm, rect, theme);
        DrawLayoutPreview(vm, rect, theme);
        if (vm.details_visible) DrawDetailsPanel(vm, rect, theme);
        else preview_handler_.Sync(notify_hwnd_, {}, L"", 0, 0, 0, 0, vm.dark,
                                   theme.bg, theme.text, false);
        // The floating card may sit over the details pane: draw it after it.
        if (ai_panel_.Visible()) {
            ai_panel_.Draw(compositor_, vm.ai_panel, theme, AiColumnRect(rect.right, rect.bottom),
                           AiPanelView::DockTargetWidth(rect.right, kSidebarRailWidthDip * scale_, scale_),
                           AiFloatingArea(rect.right, rect.bottom), scale_, motion_now_);
        }
        if (peek) DrawSidebarPeek(vm, rect, theme);
        if (!embedded_) DrawStatusBar(vm, rect, theme);
    }

    // Drag action badge (ui.md §7.8): tooltip-style flyout near the cursor.
    if (!vm.drag_badge.empty()) {
        IDWriteTextFormat* fmt = compositor_->SmallFormat();
        float tw = MeasureLayoutText(compositor_, compositor_->DwriteFactory(), fmt,
                                     vm.drag_badge);
        float bw = tw + 20 * scale_;
        float bh = 24 * scale_;
        float bx = std::min(vm.drag_badge_x + 14 * scale_, rect.right - bw - margin_);
        float by = std::min(vm.drag_badge_y + 16 * scale_, rect.bottom - bh - margin_);
        D2D1_RECT_F brc = D2D1::RectF(bx, by, bx + bw, by + bh);
        MakeBrush(dc, theme.surface_flyout, brFillHover_);
        FillRoundedRect(dc, brFillHover_.get(), brc.left, brc.top, bw, bh, 4 * scale_);
        if (vm.drag_badge_move) {
            // Moving removes the source; make it unmistakable before the drop.
            const D2D1_COLOR_F amber = D2D1::ColorF(0xD48A1A);
            MakeBrush(dc, amber, brStrokeCard_);
            dc->DrawRoundedRectangle(D2D1::RoundedRect(brc, 4 * scale_, 4 * scale_), brStrokeCard_.get(), 1.5f * scale_);
            FillRoundedRect(dc, brStrokeCard_.get(), brc.left + 3 * scale_, brc.top + 5 * scale_,
                            3 * scale_, bh - 10 * scale_, 1.5f * scale_);
        } else {
            MakeBrush(dc, theme.stroke_card, brStrokeCard_);
            dc->DrawRoundedRectangle(D2D1::RoundedRect(brc, 4 * scale_, 4 * scale_), brStrokeCard_.get(), 1.0f);
        }
        MakeBrush(dc, theme.text, brText_);
        const D2D1_COLOR_F saved_badge_bg = text_background_;
        text_background_ = BlendOver(theme.surface_flyout, theme.bg);
        DrawTextRect(dc, fmt, brText_.get(), vm.drag_badge, bx + 10 * scale_, by, tw, bh);
        text_background_ = saved_badge_bg;
    }

    if (vm.change_popover.visible) {
        const auto rc = ChangePopoverRect(vm.change_popover, rect, scale_);
        MakeBrush(dc, theme.surface_flyout, brFillHover_);
        FillRoundedRect(dc, brFillHover_.get(), rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, 8 * scale_);
        auto content = rc; content.left += 14 * scale_; content.right -= 14 * scale_;
        content.top += 10 * scale_; content.bottom -= 42 * scale_;
        size_t begin = 0;
        for (int line = 0; line < ChangePopoverLineCount(vm.change_popover) && begin < vm.change_popover.summary.size(); ++line) {
            const auto end = vm.change_popover.summary.find(L'\n', begin);
            auto line_rc = content; line_rc.top += line * 24 * scale_; line_rc.bottom = line_rc.top + 24 * scale_;
            painter_.DrawText(std::wstring_view(vm.change_popover.summary).substr(begin,
                end == std::wstring::npos ? end : end - begin), line_rc, compositor_->SmallFormat(), theme.text);
            if (end == std::wstring::npos) break;
            begin = end + 1;
        }
        content.top = rc.bottom - 38 * scale_; content.bottom = rc.bottom - 8 * scale_;
        painter_.DrawText(luling::l10n::Get(luling::l10n::StringId::ChangeView), content, compositor_->TextFormat(), theme.accent);
    }
    if (vm.teach.visible && vm.drag_badge.empty()) DrawTeachBubble(vm, rect, theme);
    if (!vm.change_popover.visible && vm.drag_badge.empty() && !vm.tooltip_text.empty() &&
        !group_wheel_.Visible()) {
        IDWriteTextFormat* fmt = compositor_->SmallFormat();
        // Multi-line tooltips ("\n"): one row per line, widest line sets the width.
        std::vector<std::wstring> tip_lines;
        for (size_t start = 0;;) {
            const size_t nl = vm.tooltip_text.find(L'\n', start);
            tip_lines.push_back(vm.tooltip_text.substr(start, nl == std::wstring::npos ? std::wstring::npos : nl - start));
            if (nl == std::wstring::npos || tip_lines.size() >= 6) break;
            start = nl + 1;
        }
        float tw = 0.0f;
        for (const auto& line : tip_lines)
            tw = std::max(tw, MeasureLayoutText(compositor_, compositor_->DwriteFactory(), fmt, line));
        const float bw = std::min(tw + 20.0f * scale_, rect.right - 16.0f * scale_);
        const float line_h = 18.0f * scale_;
        const float bh = tip_lines.size() > 1
            ? 10.0f * scale_ + line_h * static_cast<float>(tip_lines.size()) : 28.0f * scale_;
        const float bx = std::clamp(vm.tooltip_x + 12.0f * scale_, 8.0f * scale_,
            std::max(8.0f * scale_, rect.right - bw - 8.0f * scale_));
        float tipY = vm.hover_region == HitTestResult::StatusBarCancelSearch
            ? rect.bottom - status_height_ - bh - 8.0f * scale_ : vm.tooltip_y + 18.0f * scale_;
        if (vm.hover_region == HitTestResult::RowFolderSize && tipY + bh > rect.bottom - 8.0f * scale_ &&
            vm.tooltip_y - bh - 18.0f * scale_ >= 8.0f * scale_)
            tipY = vm.tooltip_y - bh - 18.0f * scale_;
        const float by = std::clamp(tipY, 8.0f * scale_,
            std::max(8.0f * scale_, rect.bottom - bh - 8.0f * scale_));
        const D2D1_RECT_F tipRc = D2D1::RectF(bx, by, bx + bw, by + bh);
        MakeBrush(dc, theme.surface_flyout, brFillHover_);
        FillRoundedRect(dc, brFillHover_.get(), bx, by, bw, bh, 4.0f * scale_);
        MakeBrush(dc, theme.stroke_card, brStrokeCard_);
        dc->DrawRoundedRectangle(D2D1::RoundedRect(tipRc, 4.0f * scale_, 4.0f * scale_),
            brStrokeCard_.get(), 1.0f);
        MakeBrush(dc, theme.text, brText_);
        const D2D1_COLOR_F saved_tip_bg = text_background_;
        text_background_ = BlendOver(theme.surface_flyout, theme.bg);
        if (tip_lines.size() > 1) {
            for (size_t li = 0; li < tip_lines.size(); ++li)
                DrawTextRect(dc, fmt, brText_.get(), tip_lines[li], bx + 10.0f * scale_,
                    by + 5.0f * scale_ + line_h * static_cast<float>(li), bw - 20.0f * scale_, line_h);
        } else {
            DrawTextRect(dc, fmt, brText_.get(), vm.tooltip_text,
                bx + 10.0f * scale_, by, bw - 20.0f * scale_, bh);
        }
        text_background_ = saved_tip_bg;
    }
    if (group_wheel_.Visible())
        group_wheel_.Draw(dc, compositor_->DwriteFactory(), compositor_->TextFormat(), theme);
    if (window_switcher_.IsOpen())
        window_switcher_.Draw(dc, compositor_->DwriteFactory(), compositor_->TextFormat(), theme);
    if (window_overview_.IsOpen())
        window_overview_.Draw(dc, compositor_->DwriteFactory(), compositor_->TextFormat(), theme);

}

ID2D1Bitmap* MainRenderer::LogoBitmap() {
    ID2D1DeviceContext* dc = compositor_ ? compositor_->Dc() : nullptr;
    if (!dc) return nullptr;
    if (logo_bitmap_.get() && logo_dc_ == dc && std::abs(logo_scale_ - scale_) <= 0.001f) {
        return logo_bitmap_.get();
    }
    logo_bitmap_.reset();
    logo_dc_ = nullptr;
    // Decode well above the on-screen size so the mark stays crisp at high DPI.
    const int px = std::max(32, static_cast<int>(48.0f * scale_ + 0.5f));
    HICON icon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr),
        MAKEINTRESOURCEW(IDI_LULING), IMAGE_ICON, px, px, LR_DEFAULTCOLOR));
    if (!icon) return nullptr;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> wicBitmap;
    ComPtr<IWICFormatConverter> converter;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&wic))) &&
        SUCCEEDED(wic->CreateBitmapFromHICON(icon, &wicBitmap)) &&
        SUCCEEDED(wic->CreateFormatConverter(&converter)) &&
        SUCCEEDED(converter->Initialize(wicBitmap.get(), GUID_WICPixelFormat32bppPBGRA,
                                        WICBitmapDitherTypeNone, nullptr, 0.0,
                                        WICBitmapPaletteTypeMedianCut))) {
        dc->CreateBitmapFromWicBitmap(converter.get(), nullptr, &logo_bitmap_);
    }
    DestroyIcon(icon);
    if (logo_bitmap_.get()) {
        logo_dc_ = dc;
        logo_scale_ = scale_;
    }
    return logo_bitmap_.get();
}

bool MainRenderer::ScrollTitleClock(float x, float y, float steps) {
    const D2D1_RECT_F rc = title_clock_rect_;
    if (rc.right <= rc.left || x < rc.left || x >= rc.right || y < rc.top || y >= rc.bottom)
        return false;
    if (title_clock_max_scroll_ <= 0.0f) return false;
    title_clock_scroll_ = std::clamp(title_clock_scroll_ - steps * 16.0f * scale_, 0.0f,
                                     title_clock_max_scroll_);
    return true;
}

bool MainRenderer::TickTitleClock(ULONGLONG now) {
    if (title_clock_rect_.right <= title_clock_rect_.left) return false;
    if (!title_clock_page_since_) {
        title_clock_page_since_ = now;
        return false;
    }
    constexpr ULONGLONG kFirstHold = 14000;
    constexpr ULONGLONG kOtherHold = 8000;
    constexpr ULONGLONG kSlide = 320;
    if (title_clock_slide_start_) {
        if (now - title_clock_slide_start_ >= kSlide) {
            title_clock_slide_start_ = 0;
            return false;
        }
        return true;
    }
    const ULONGLONG hold = title_clock_page_ == 0 ? kFirstHold : kOtherHold;
    if (now - title_clock_page_since_ < hold) return false;
    title_clock_page_ = (title_clock_page_ + 1) % 3;
    title_clock_page_since_ = now;
    title_clock_slide_start_ = now;
    return true;
}

void MainRenderer::NextTitleClockPage(ULONGLONG now) {
    if (title_clock_rect_.right <= title_clock_rect_.left) return;
    title_clock_page_ = (title_clock_page_ + 1) % 3;
    title_clock_page_since_ = now;
    title_clock_slide_start_ = now;
}

void MainRenderer::DrawTitleClock(ID2D1DeviceContext* dc, const WindowViewModel& vm,
                                  const Theme& theme, const D2D1_RECT_F& frame) {
    title_clock_rect_ = frame;
    title_clock_scroll_ = 0.0f;
    title_clock_max_scroll_ = 0.0f;

    SYSTEMTIME now{};
    GetLocalTime(&now);
    static int cached_key = -1;
    static calendar::DayInfo cached_day;
    const int key = now.wYear * 100000000 + now.wMonth * 1000000 + now.wDay * 10000 +
                    now.wHour * 100 + now.wMinute;
    if (key != cached_key) {
        cached_key = key;
        cached_day = calendar::Describe(now.wYear, now.wMonth, now.wDay);
    }

    MakeBrush(dc, WithAlpha(theme.text, vm.dark ? 0.07f : 0.05f), brFillHover_);
    FillRoundedRect(dc, brFillHover_.get(), frame.left, frame.top,
                    frame.right - frame.left, frame.bottom - frame.top, 8.0f * scale_);

    const float left = frame.left + 10.0f * scale_;
    const float right = frame.right - 10.0f * scale_;
    const float mid = (left + right) * 0.5f;
    const float frame_h = frame.bottom - frame.top;
    const float h1 = 16.0f * scale_;
    const float h2 = 14.0f * scale_;
    const float h2c = 13.0f * scale_;
    // Secondary text derives from theme.text so pale themes keep contrast.
    const D2D1_COLOR_F secondary = WithAlpha(theme.text, 0.72f);

    const ULONGLONG tick = GetTickCount64();
    if (!title_clock_page_since_) title_clock_page_since_ = tick;
    constexpr ULONGLONG kSlide = 320;
    float slide = 1.0f;
    if (title_clock_slide_start_) {
        const ULONGLONG elapsed = tick - title_clock_slide_start_;
        slide = elapsed >= kSlide ? 1.0f : static_cast<float>(elapsed) / kSlide;
    }
    // OutCubic, matching the Fluent motion used elsewhere.
    const float eased = 1.0f - std::pow(1.0f - slide, 3.0f);
    const float page_h = frame.bottom - frame.top;

    auto aligned = [&](const std::wstring& text, IDWriteTextFormat* format,
                       ID2D1SolidColorBrush* brush, float cell_left, float cell_right,
                       float top, float height, bool right_align) {
        const float width = MeasureLayoutText(compositor_, compositor_->DwriteFactory(),
                                              format, text);
        const float x = right_align ? cell_right - width : cell_left;
        DrawTextRect(dc, format, brush, text, x, top, width + 1.0f * scale_, height);
    };

    auto draw_page = [&](int page, float top) {
        const float centered_top = top + (frame_h - (h1 + h2)) * 0.5f;
        const float page1_top = top + (frame_h - (h1 + 13.0f * scale_)) * 0.5f;
        const float stacked_top = top + 1.5f * scale_;
        if (page == 0) {
            wchar_t time_text[16]{};
            swprintf_s(time_text, L"%02u:%02u", now.wHour, now.wMinute);
            static const wchar_t* const kWeek[7] = {L"周日", L"周一", L"周二", L"周三",
                                                    L"周四", L"周五", L"周六"};
            wchar_t date_text[24]{};
            swprintf_s(date_text, L"%04d-%02d-%02d", now.wYear, now.wMonth, now.wDay);
            std::wstring lunar = cached_day.ganzhi;
            if (lunar.size() > 1 && lunar.back() == L'年') lunar.pop_back();
            if (!cached_day.lunar_text.empty()) {
                if (!lunar.empty()) lunar += L" ";
                lunar += cached_day.lunar_text;
            }
            MakeBrush(dc, theme.text, brText_);
            aligned(time_text, compositor_->HeaderFormat(), brText_.get(), left, mid,
                    centered_top, h1, false);
            MakeBrush(dc, secondary, brTextSecondary_);
            aligned(date_text, compositor_->TabFormat(), brTextSecondary_.get(), mid, right,
                    centered_top, h1, true);
            aligned(kWeek[cached_day.weekday & 7], compositor_->TabFormat(),
                    brTextSecondary_.get(), left, mid, centered_top + h1, h2, false);
            aligned(lunar, compositor_->TabFormat(), brTextSecondary_.get(), mid, right,
                    centered_top + h1, h2, true);
            return;
        }

        if (page == 1) {
            static int info_day = -1;
            static std::wstring next_festival;
            static int next_festival_days = 0;
            const int day_key = now.wYear * 10000 + now.wMonth * 100 + now.wDay;
            if (day_key != info_day) {
                info_day = day_key;
                next_festival.clear();
                next_festival_days = 0;
                calendar::NextFestival(now.wYear, now.wMonth, now.wDay, next_festival,
                                       next_festival_days);
            }
            std::wstring line1;
            std::wstring term_line;
            const bool term_today = !cached_day.solar_term.empty();
            bool accent = term_today;
            if (term_today) {
                // A solar term outranks festivals: on the term's own day the card
                // names it and shows its description instead of the countdown.
                line1 = cached_day.solar_term;
                term_line = calendar::SolarTermDescription(cached_day.solar_term);
            } else {
                // Recompute the terms for the day on screen. Caching them across days
                // let one half of this line use yesterday's date, which showed up as
                // "霜降15天—今天—1天立冬" on the day 立冬 itself.
                std::wstring prev_term, next_term;
                int prev_term_days = 0, next_term_days = 0;
                calendar::SolarTermsAround(now.wYear, now.wMonth, now.wDay, prev_term,
                                           prev_term_days, next_term, next_term_days);
                if (!cached_day.festival.empty()) {
                    line1 = cached_day.festival;
                    accent = true;
                } else if (!next_festival.empty()) {
                    wchar_t text[64]{};
                    swprintf_s(text, L"距离 %s %d 天", next_festival.c_str(), next_festival_days);
                    line1 = text;
                    accent = true;
                }
                if (!prev_term.empty()) {
                    term_line = prev_term;
                    if (prev_term_days > 0) term_line += std::to_wstring(prev_term_days) + L"天";
                }
                term_line += l10n::Pick(L"—今天—", L"—today—");
                if (!next_term.empty()) {
                    if (next_term_days > 0) term_line += std::to_wstring(next_term_days) + L"天";
                    term_line += next_term;
                }
            }
            MakeBrush(dc, accent ? theme.accent : secondary,
                      accent ? brAccent_ : brTextSecondary_);
            DrawTextRect(dc, compositor_->HeaderFormat(),
                         accent ? brAccent_.get() : brTextSecondary_.get(), line1,
                         left, page1_top, right - left, h1);
            MakeBrush(dc, secondary, brTextSecondary_);
            DrawTextRect(dc, compositor_->SmallFormat(), brTextSecondary_.get(), term_line,
                         left, page1_top + h1, right - left, 12.0f * scale_);
            return;
        }

        MakeBrush(dc, secondary, brTextSecondary_);
        DrawTextRect(dc, compositor_->TabFormat(), brTextSecondary_.get(),
                     l10n::Pick(L"最近日程", L"Upcoming"), left, stacked_top, right - left, h1);
        DrawTextRect(dc, compositor_->TabFormat(), brTextSecondary_.get(),
                     vm.clock_schedule_1.empty() ? l10n::Pick(L"暂无日程", L"No schedules")
                                                 : vm.clock_schedule_1,
                     left, stacked_top + h1, right - left, h2c);
        DrawTextRect(dc, compositor_->TabFormat(), brTextSecondary_.get(), vm.clock_schedule_2,
                     left, stacked_top + h1 + h2c, right - left, h2c);
    };

    dc->PushAxisAlignedClip(frame, D2D1_ANTIALIAS_MODE_ALIASED);
    if (slide < 1.0f) {
        // Old page slides up while the new one rises from below.
        draw_page((title_clock_page_ + 2) % 3, frame.top - eased * page_h);
    }
    draw_page(title_clock_page_, frame.top + (1.0f - eased) * page_h);
    dc->PopAxisAlignedClip();
}

void MainRenderer::DrawTitleBar(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme) {
    ID2D1DeviceContext* dc = compositor_->Dc();
    const float y = 0.0f;
    const float h = title_bar_height_;
    const float right = rect.right;

    // Product mark: the packaged app icon; the monogram is the fallback.
    float x = 12.0f * scale_;
    const float mark = 24.0f * scale_;
    const float markY = (h - mark) * 0.5f;
    const D2D1_RECT_F toggleRc = SidebarToggleRect(right);
    const bool hasToggle = toggleRc.right > toggleRc.left;
    if (hasToggle) {
        DrawButton(toggleRc, theme,
            IsHovered(vm, HitTestResult::SidebarToggle) ? theme.fill_hover : kTransparent,
            L"", L"", theme.text_secondary, true, true);
        const float cx = (toggleRc.left + toggleRc.right) * 0.5f;
        const float cy = (toggleRc.top + toggleRc.bottom) * 0.5f;
        const float stroke = 1.25f * scale_;
        const auto frame = D2D1::RectF(cx - 7.5f * scale_, cy - 6.5f * scale_,
                                     cx + 7.5f * scale_, cy + 6.5f * scale_);
        MakeBrush(dc, theme.text_secondary, brTextSecondary_);
        dc->DrawRoundedRectangle(D2D1::RoundedRect(frame, 2.75f * scale_, 2.75f * scale_),
                                 brTextSecondary_.get(), stroke);
        const bool expanded = !sidebar_collapsed_ || SidebarPeekVisible(right);
        const float divider = frame.left + (expanded ? 5.0f : 3.75f) * scale_;
        const float inset = expanded ? 0.0f : 3.25f * scale_;
        dc->DrawLine({divider, frame.top + inset}, {divider, frame.bottom - inset},
                     brTextSecondary_.get(), stroke);
        if (!expanded) {
            for (float edge : {frame.top + inset, frame.bottom - inset})
                dc->FillEllipse(D2D1::Ellipse({divider, edge}, stroke * 0.5f, stroke * 0.5f),
                                brTextSecondary_.get());
        }
    }
    if (hasToggle && sidebar_collapsed_) {
        // Rail: the toggle stands in for the brand mark.
    } else if (ID2D1Bitmap* logo = LogoBitmap()) {
        dc->DrawBitmap(logo, D2D1::RectF(x, markY, x + mark, markY + mark), 1.0f,
                       D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
    } else {
        MakeBrush(dc, theme.accent, brAccent_);
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + mark * 0.5f, markY + mark * 0.5f),
                                      mark * 0.5f, mark * 0.5f), brAccent_.get());
        ComPtr<IDWriteTextFormat> markFmt;
        typography::CreateTextFormat(compositor_->DwriteFactory(),
            {typography::FontRole::Display, 11.0f * scale_, DWRITE_FONT_WEIGHT_SEMI_BOLD},
            &markFmt);
        if (markFmt.get()) {
            markFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            markFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            MakeBrush(dc, theme.accent_text, brAccentText_);
            DrawTextRect(dc, markFmt.get(), brAccentText_.get(), L"L", x, markY, mark, mark);
        }
    }
    x += mark + 8.0f * scale_;
    const float brandRight = EffectiveSidebarWidth(right) - 12.0f * scale_;
    const WindowIdentityGeometry identity = WindowIdentityLayout(vm, right);
    if (identity.hit.right > identity.hit.left) {
        // Multi-window: this window's dot and name replace the product name.
        const bool compact = identity.hit.right - identity.hit.left < 30.0f * scale_;
        if (!compact) {
            if (IsHovered(vm, HitTestResult::WindowIdentity)) {
                MakeBrush(dc, theme.fill_hover, brFillHover_);
                const float radius = theme.radius_control * scale_;
                dc->FillRoundedRectangle(D2D1::RoundedRect(identity.hit, radius, radius), brFillHover_.get());
            }
            MakeBrush(dc, HexColor(vm.window_identity_rgb), brAccent_);
            dc->FillEllipse(D2D1::Ellipse(identity.dot, identity.dot_radius, identity.dot_radius), brAccent_.get());
            const float text_x = identity.dot.x + identity.dot_radius + 6.0f * scale_;
            MakeBrush(dc, theme.text, brText_);
            DrawTextEndEllipsis(dc, compositor_->DwriteFactory(), compositor_->HeaderFormat(),
                                brText_.get(), vm.window_identity_name, text_x, 0.0f,
                                identity.hit.right - 6.0f * scale_ - text_x, h);
        } else {
            // Collapsed rail: the dot alone, ringed in the title bar color.
            MakeBrush(dc, theme.surface_title, brAccent_);
            dc->FillEllipse(D2D1::Ellipse(identity.dot, identity.dot_radius + 1.5f * scale_,
                                          identity.dot_radius + 1.5f * scale_), brAccent_.get());
            MakeBrush(dc, HexColor(vm.window_identity_rgb), brAccent_);
            dc->FillEllipse(D2D1::Ellipse(identity.dot, identity.dot_radius, identity.dot_radius), brAccent_.get());
        }
    } else {
        const std::wstring appName = l10n::Get(l10n::StringId::AppName);
        const float nameWidth = MeasureLayoutText(compositor_, compositor_->DwriteFactory(),
            compositor_->HeaderFormat(), appName);
        if (x + nameWidth <= brandRight) {
            MakeBrush(dc, theme.text, brText_);
            DrawTextRect(dc, compositor_->HeaderFormat(), brText_.get(), appName,
                x, 0.0f, nameWidth + 1.0f * scale_, h);
            x += nameWidth + 12.0f * scale_;
            const auto description = l10n::Get(l10n::StringId::AppDescription);
            const float descriptionWidth = MeasureLayoutText(compositor_, compositor_->DwriteFactory(),
                compositor_->SmallFormat(), description);
            if (x + descriptionWidth <= brandRight) {
                MakeBrush(dc, theme.text_secondary, brTextSecondary_);
                DrawTextRect(dc, compositor_->SmallFormat(), brTextSecondary_.get(), description,
                    x, 0.0f, descriptionWidth + 1.0f * scale_, h);
            }
        }
    }

    const float ctrlW = 46.0f * scale_;
    const TitleChrome chrome = MakeTitleChrome(right, scale_, h);

    const TabStripMetrics strip = ComputeTabStrip(vm, rect.right);
    const float tabH = strip.h;
    const float tabY = strip.y;
    auto drawTab = [&](size_t i, float left, bool raised) {
        const bool active = vm.tabs[i].active;
        const bool pinned = vm.tabs[i].pinned;
        const float tabW = strip.Width(vm, i);
        const bool hovered = IsHovered(vm, HitTestResult::Tab, static_cast<int>(i)) ||
                             IsHovered(vm, HitTestResult::TabClose, static_cast<int>(i));
        // No inverse shoulders: the plate is a plain rounded rectangle that
        // meets the sheet edge without the flared corners.
        ChromeTabShape shape;
        shape.top_radius = theme.radius_control * scale_;
        shape.bottom_radius = shape.top_radius;
        shape.connect_bottom = false;
        const float tabTop = tabY;
        const float tabBottom = std::round(h) - control_gap_;
        const D2D1_RECT_F tabRc = D2D1::RectF(left, tabTop, left + tabW, tabBottom);
        if (raised) {
            D2D1_RECT_F shadow = tabRc;
            shadow.left += 1.0f * scale_;
            shadow.top += 2.0f * scale_;
            shadow.right -= 1.0f * scale_;
            shadow.bottom += 1.0f * scale_;
            MakeBrush(dc, D2D1::ColorF(0.0f, 0.0f, 0.0f, vm.dark ? 0.09f : 0.07f), brFillPressed_);
            FillChromeTab(dc, brFillPressed_.get(), shadow, shape);
            MakeBrush(dc, WithAlpha(theme.surface_sheet, sheet_alpha_), brFillSelected_);
            FillChromeTab(dc, brFillSelected_.get(), tabRc, shape);
        } else if (active) {
            if (!vm.window_active) {
                // An inactive window keeps the plain plate; the gradient is
                // only a focus cue.
                MakeBrush(dc, vm.dark ? WithAlpha(theme.surface_sheet, sheet_alpha_)
                                      : HexColor(0xFFFFFF), brFillSelected_);
                FillChromeTab(dc, brFillSelected_.get(), tabRc, shape);
            } else {
                // Vertical preset wash: 40% at the top edge fading to nothing
                // at the bottom, so the plate never ends in a hard band.
                const float top_alpha = vm.dark ? 0.30f : 0.24f;
                D2D1_GRADIENT_STOP stops[7]{};
                int stop_count = 0;
                if (vm.tab_gradient >= kTabGradientCount) {
                    // 自定义: any one, two or three picked colours; the set
                    // ones spread evenly from top to bottom.
                    uint32_t picks[3]{};
                    int pick_count = 0;
                    if (vm.has_tab_gradient_start) picks[pick_count++] = vm.tab_gradient_start;
                    if (vm.has_tab_gradient_mid) picks[pick_count++] = vm.tab_gradient_mid;
                    if (vm.has_tab_gradient_end) picks[pick_count++] = vm.tab_gradient_end;
                    if (pick_count == 0) {
                        stops[0] = {0.0f, WithAlpha(theme.accent, top_alpha)};
                        stops[1] = {1.0f, WithAlpha(theme.accent, 0.0f)};
                        stop_count = 2;
                    } else if (pick_count == 1) {
                        const D2D1_COLOR_F only = HexColor(picks[0]);
                        stops[0] = {0.0f, WithAlpha(only, top_alpha)};
                        stops[1] = {1.0f, WithAlpha(only, 0.0f)};
                        stop_count = 2;
                    } else {
                        for (int k = 0; k < pick_count; ++k) {
                            const float pos = pick_count == 2
                                ? (k == 0 ? 0.0f : 1.0f)
                                : (k == 0 ? 0.0f : k == 1 ? 0.5f : 1.0f);
                            stops[k] = {pos, WithAlpha(HexColor(picks[k]),
                                                       top_alpha * (1.0f - pos))};
                        }
                        stop_count = pick_count;
                    }
                } else {
                    const int preset = std::clamp(vm.tab_gradient, 0, kTabGradientCount - 1);
                    const TabGradientPreset& gradient = kTabGradients[preset];
                    for (int s = 0; s < gradient.stop_count; ++s) {
                        stops[s] = {gradient.stops[s].pos,
                                    WithAlpha(HexColor(gradient.stops[s].rgb),
                                              top_alpha * (1.0f - gradient.stops[s].pos))};
                    }
                    stop_count = gradient.stop_count;
                }
                ComPtr<ID2D1GradientStopCollection> collection;
                ComPtr<ID2D1LinearGradientBrush> wash;
                if (stop_count > 0 &&
                    SUCCEEDED(dc->CreateGradientStopCollection(stops, stop_count,
                                                               &collection)) && collection.get() &&
                    SUCCEEDED(dc->CreateLinearGradientBrush(
                        D2D1::LinearGradientBrushProperties(
                            D2D1::Point2F(tabRc.left, tabRc.top),
                            D2D1::Point2F(tabRc.left, tabRc.bottom)),
                        collection.get(), &wash)) && wash.get()) {
                    FillChromeTab(dc, wash.get(), tabRc, shape);
                } else {
                    MakeBrush(dc, vm.dark ? WithAlpha(theme.surface_sheet, sheet_alpha_)
                                          : HexColor(0xFFFFFF), brFillSelected_);
                    FillChromeTab(dc, brFillSelected_.get(), tabRc, shape);
                }
            }
        } else {
            // Grouped tabs get a tinted body; ungrouped keep the stock look.
            const bool has_color = vm.tabs[i].color_rgb != 0;
            if (has_color) {
                D2D1_COLOR_F tint = HexColor(vm.tabs[i].color_rgb);
                tint.a *= hovered ? 0.16f : 0.10f;
                MakeBrush(dc, tint, brFillHover_);
                FillChromeTab(dc, brFillHover_.get(), tabRc, shape);
            } else if (hovered) {
                // Hover plate: a light wash that fades toward the bottom.
                const D2D1_GRADIENT_STOP stops[] = {
                    {0.0f, WithAlpha(theme.text, vm.dark ? 0.09f : 0.055f)},
                    {1.0f, WithAlpha(theme.text, vm.dark ? 0.025f : 0.015f)}};
                ComPtr<ID2D1GradientStopCollection> collection;
                ComPtr<ID2D1LinearGradientBrush> wash;
                if (SUCCEEDED(dc->CreateGradientStopCollection(stops, 2, &collection)) &&
                    collection.get() &&
                    SUCCEEDED(dc->CreateLinearGradientBrush(
                        D2D1::LinearGradientBrushProperties(
                            D2D1::Point2F(tabRc.left, tabRc.top),
                            D2D1::Point2F(tabRc.left, tabRc.bottom)),
                        collection.get(), &wash)) && wash.get()) {
                    FillChromeTab(dc, wash.get(), tabRc, shape);
                } else {
                    MakeBrush(dc, theme.fill_hover, brFillHover_);
                    FillChromeTab(dc, brFillHover_.get(), tabRc, shape);
                }
            } else {
                MakeBrush(dc, kTransparent, brFillHover_);
                FillChromeTab(dc, brFillHover_.get(), tabRc, shape);
            }
        }
        if (vm.tabs[i].flash > 0.0f) {
            MakeBrush(dc, WithAlpha(theme.accent, (vm.dark ? 0.34f : 0.26f) * vm.tabs[i].flash), brFillHover_);
            FillChromeTab(dc, brFillHover_.get(), tabRc, shape);
        }
        // Grouped tabs draw the same top strip as the ungrouped active tab,
        // just in their group color instead of the accent.
        const float r = shape.top_radius;
        const bool has_color = vm.tabs[i].color_rgb != 0;
        if (has_color) {
            D2D1_COLOR_F line = HexColor(vm.tabs[i].color_rgb);
            if (!active) line.a *= 0.55f;
            MakeBrush(dc, line, brAccent_);
            FillChromeTabAccent(dc, brAccent_.get(), tabRc, shape, 2.0f * scale_);
        }
        if (active && vm.window_active) {
            MakeBrush(dc, vm.tabs[i].color_rgb ? HexColor(vm.tabs[i].color_rgb) : theme.accent, brAccent_);
            FillRoundedRect(dc, brAccent_.get(), tabRc.left + 15*scale_, tabRc.bottom - 3*scale_,
                std::min(28*scale_, tabW - 24*scale_), 2*scale_, scale_);
        }
        if ((pinned && !vm.show_pinned_tab_names) || (strip.compact && !pinned && !active)) {
            // Chrome pinned tab, or a crowded inactive tab: centered icon, no
            // title, no close button (the tooltip names it).
            DrawIconText(left, tabY, tabW, tabH,
                vm.tabs[i].title.empty() ? kIconFolder
                    : vm.tabs[i].title == luling::l10n::Get(luling::l10n::StringId::Settings)
                        ? kIconSettings : kIconFolder, L"[]",
                active ? theme.icon_folder : theme.text_secondary, 0.85f);
            return;
        }
        const float markerReserve = vm.tabs[i].marker_rgb != 0 ? 12.0f * scale_ : 0.0f;
        if (markerReserve > 0.0f) {
            MakeBrush(dc, HexColor(vm.tabs[i].marker_rgb), brAccent_);
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(left + 10.0f * scale_,
                tabY + tabH * 0.5f), 3.0f * scale_, 3.0f * scale_), brAccent_.get());
        }
        DrawIconText(left + 6.0f * scale_ + markerReserve, tabY, 16.0f * scale_, tabH,
            vm.tabs[i].title == luling::l10n::Get(luling::l10n::StringId::Settings)
                ? kIconSettings : kIconFolder, L"[]",
            active ? theme.icon_folder : theme.text_secondary, 0.85f);
        MakeBrush(dc, theme.text, brText_);
        const bool show_close = TabCloseVisible(vm, static_cast<int>(i), tabW, scale_);
        const float closeSz = kTabCloseSizeDip * scale_;
        const float closePad = kTabClosePadDip * scale_;
        const float closeReserve = show_close ? (closePad + closeSz + 6.0f * scale_)
                                              : 6.0f * scale_;
        const float titleLeft = left + 24.0f * scale_ + markerReserve;
        DrawTabTitle(dc, compositor_->DwriteFactory(), compositor_->TabFormat(), brText_.get(),
                     vm.tabs[i].title, titleLeft, tabY,
                     std::max(0.0f, tabW - 24.0f * scale_ - markerReserve - closeReserve), tabH, scale_);
        if (show_close) {
            const float closeY = tabY + (tabH - closeSz) * 0.5f;
            const float closeX = left + tabW - closePad - closeSz;
            if (IsHovered(vm, HitTestResult::TabClose, static_cast<int>(i))) {
                MakeBrush(dc, theme.fill_hover, brFillPressed_);
                FillRoundedRect(dc, brFillPressed_.get(), closeX, closeY, closeSz, closeSz, r);
            }
            DrawIconText(closeX, closeY, closeSz, closeSz,
                kIconCloseSmall, L"x", theme.text_secondary, 0.62f);
        }
    };
    const int dragI = vm.tab_drag_index;
    // Group chips sit at run starts: Edge-style solid blocks, not pill badges.
    auto brighten = [&](const D2D1_COLOR_F& c) {
        // Toward white (dark theme) or black (light) for readable chip text.
        D2D1_COLOR_F out = c;
        const float t = 0.35f;
        const float target = vm.dark ? 1.0f : 0.0f;
        out.r += (target - out.r) * t;
        out.g += (target - out.g) * t;
        out.b += (target - out.b) * t;
        out.a = 1.0f;
        return out;
    };
    if (!vertical_tabs_) {
    // Overflowing strip: tabs are clipped between the scroll arrows and fade
    // out toward an edge that has more tabs beyond it. An opacity mask keeps
    // the fade correct over wallpapers and translucent chrome.
    bool tabLayer = false;
    if (strip.overflow && strip.view_right > strip.view_left) {
        const float view = strip.view_right - strip.view_left;
        const float fade = std::min(24.0f * scale_, view * 0.25f) / view;
        const D2D1_GRADIENT_STOP stops[] = {
            {0.0f, D2D1::ColorF(0, 0, 0, strip.scroll > 0.5f ? 0.0f : 1.0f)},
            {fade, D2D1::ColorF(0, 0, 0, 1.0f)},
            {1.0f - fade, D2D1::ColorF(0, 0, 0, 1.0f)},
            {1.0f, D2D1::ColorF(0, 0, 0, strip.scroll < strip.max_scroll - 0.5f ? 0.0f : 1.0f)}};
        ComPtr<ID2D1GradientStopCollection> collection;
        ComPtr<ID2D1LinearGradientBrush> mask;
        if (SUCCEEDED(dc->CreateGradientStopCollection(stops, 4, &collection)) && collection.get() &&
            SUCCEEDED(dc->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(strip.view_left, 0.0f),
                                                    D2D1::Point2F(strip.view_right, 0.0f)),
                collection.get(), &mask)) && mask.get()) {
            dc->PushLayer(D2D1::LayerParameters1(D2D1::RectF(strip.view_left, 0.0f, strip.view_right, h),
                                                 nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                                 D2D1::IdentityMatrix(), 1.0f, mask.get(),
                                                 D2D1_LAYER_OPTIONS1_NONE), nullptr);
            tabLayer = true;
        }
    }
    for (const auto& chip : strip.chips) {
        if (chip.group < 0 || chip.group >= static_cast<int>(vm.tab_groups.size())) continue;
        const TabGroupView& gv = vm.tab_groups[static_cast<size_t>(chip.group)];
        const D2D1_COLOR_F gc = HexColor(gv.color_rgb);
        const float ch = strip.h - 8.0f * scale_;
        // Chip drag: the group's chip floats with its run (alone if collapsed).
        float chipLeft = chip.left + gv.x_offset;
        if (vm.tab_drag_chip && dragI >= 0 && dragI < static_cast<int>(vm.tabs.size()) &&
            vm.tabs[static_cast<size_t>(dragI)].group == chip.group) {
            chipLeft = gv.collapsed ? vm.tab_drag_x
                                    : vm.tab_drag_x - chip.width - 4.0f * scale_;
        }
        const D2D1_RECT_F rc = D2D1::RectF(chipLeft, strip.y + 4.0f * scale_,
                                           chipLeft + chip.width,
                                           strip.y + 4.0f * scale_ + ch);
        const bool chip_hovered = IsHovered(vm, HitTestResult::TabGroup, chip.group);
        const bool named = !gv.name.empty();
        D2D1_COLOR_F fill = gc;
        fill.a *= named ? (chip_hovered ? 0.42f : 0.32f)
                        : (chip_hovered ? 1.0f : 0.85f);
        MakeBrush(dc, fill, brFillHover_);
        FillRoundedRect(dc, brFillHover_.get(), rc.left, rc.top, chip.width, ch,
                        5.0f * scale_);
        if (named) {
            MakeBrush(dc, brighten(gc), brText_);
            DrawTextRect(dc, compositor_->SmallFormat(), brText_.get(), gv.name,
                rc.left + 8.0f * scale_, rc.top, chip.width - 16.0f * scale_, ch);
        }
    }
    int activeI = -1;
    const int dragN = std::max(1, vm.tab_drag_count);
    auto inDragRun = [&](int i) { return dragI >= 0 && i >= dragI && i < dragI + dragN; };
    for (size_t i = 0; i < vm.tabs.size(); ++i) {
        if (vm.tabs[i].hidden) continue;
        if (inDragRun(static_cast<int>(i))) continue;
        if (vm.tabs[i].active) {
            activeI = static_cast<int>(i);
            continue;
        }
        const float extra = i < strip.extra.size() ? strip.extra[i] : 0.0f;
        const float left = strip.x0
            + (static_cast<float>(i) + vm.tabs[i].x_offset) * strip.pitch + extra;
        drawTab(i, left, false);
    }
    if (activeI >= 0 && !inDragRun(activeI) && !vm.tabs[static_cast<size_t>(activeI)].hidden) {
        const size_t i = static_cast<size_t>(activeI);
        const float extra = i < strip.extra.size() ? strip.extra[i] : 0.0f;
        const float left = strip.x0
            + (static_cast<float>(i) + vm.tabs[i].x_offset) * strip.pitch + extra;
        drawTab(i, left, false);
    }
    // Another window dragged over this strip: the strip lights up and a bar
    // marks where its tabs would land, pulsing until the drag is released.
    if (vm.window_drop_index >= 0 && !vm.tabs.empty()) {
        const int count = static_cast<int>(vm.tabs.size());
        const int at = std::clamp(vm.window_drop_index, 0, count);
        float drop_x = strip.x0;
        if (at < count) {
            const float extra = at < static_cast<int>(strip.extra.size()) ? strip.extra[static_cast<size_t>(at)] : 0.0f;
            drop_x = strip.x0 + (static_cast<float>(at) + vm.tabs[static_cast<size_t>(at)].x_offset) * strip.pitch + extra;
        } else {
            const size_t last = static_cast<size_t>(count - 1);
            const float extra = static_cast<int>(last) < static_cast<int>(strip.extra.size()) ? strip.extra[last] : 0.0f;
            drop_x = strip.x0 + (static_cast<float>(last) + vm.tabs[last].x_offset) * strip.pitch + extra +
                strip.Width(vm, last);
        }
        const float phase = static_cast<float>(GetTickCount64() % 1200) / 1200.0f;
        const float pulse = 0.65f + 0.35f * (0.5f + 0.5f * std::sin(phase * 6.2831853f));
        const float band_right = chrome.group_left > strip.x0 ? chrome.group_left : strip.x0 + 24.0f * scale_;
        MakeBrush(dc, WithAlpha(theme.accent, 0.10f * pulse), brFillHover_);
        FillRoundedRect(dc, brFillHover_.get(), strip.x0, strip.y,
                        std::max(24.0f * scale_, band_right - strip.x0), strip.h, 6.0f * scale_);
        MakeBrush(dc, WithAlpha(theme.accent, 0.9f * pulse), brAccent_);
        FillRoundedRect(dc, brAccent_.get(), drop_x - 1.5f * scale_, strip.y + 3.0f * scale_,
                        3.0f * scale_, std::max(6.0f * scale_, strip.h - 6.0f * scale_), 1.5f * scale_);
    }
    // The dragged run floats as one block (browser group drag); collapsed
    // members stay hidden and do not take float width.
    if (dragI >= 0 && dragI < static_cast<int>(vm.tabs.size())) {
        float floatX = vm.tab_drag_x;
        for (int k = 0; k < dragN && dragI + k < static_cast<int>(vm.tabs.size()); ++k) {
            if (vm.tabs[static_cast<size_t>(dragI + k)].hidden) continue;
            drawTab(static_cast<size_t>(dragI + k), floatX, true);
            floatX += strip.pitch;
        }
    }

    // The tab and sheet form one surface; a straight rule here breaks the shoulders.

    if (tabLayer) dc->PopLayer();
    if (strip.overflow) {
        for (const int direction : {-1, 1}) {
            const float ax = direction < 0 ? strip.view_left - strip.arrow_w : strip.view_right;
            const bool enabled = direction < 0 ? strip.scroll > 0.5f : strip.scroll < strip.max_scroll - 0.5f;
            // At either end the arrow disappears; its slot stays empty so the
            // tabs do not shift.
            if (!enabled) continue;
            const bool hot = IsHovered(vm, HitTestResult::TabScroll, direction);
            DrawButton(D2D1::RectF(ax, tabY, ax + strip.arrow_w, tabY + tabH), theme,
                       hot ? theme.fill_hover : kTransparent,
                       direction < 0 ? kIconChevronLeft : kIconChevronRight, direction < 0 ? L"<" : L">",
                       theme.text_secondary, true, true, 0.7f);
        }
    }
    x = strip.new_x;
    // New tab button follows the final rest slot (not the sliding tabs); a
    // scrolling strip pins it to the right edge.
    D2D1_RECT_F newRc = D2D1::RectF(x, tabY, x + 32 * scale_, tabY + tabH);
    DrawButton(newRc, theme, IsHovered(vm, HitTestResult::TabNew) ? theme.fill_hover : kTransparent,
        kIconAdd, L"+", theme.text_secondary, true, true);
    // Clock card pinned to the right of the tab strip, at a fixed width.
    if (vm.settings_show_title_clock && TitleClockVisible(right, scale_)) {
        DrawTitleClock(dc, vm, theme,
                       TitleClockBounds(right, h, scale_,
                                        window_manager_visible_ ? 36.0f * scale_ : 0.0f));
    } else {
        title_clock_rect_ = {};
        title_clock_scroll_ = 0.0f;
        title_clock_max_scroll_ = 0.0f;
    }

    } else {
        // Vertical tabs: the title bar hosts the address row; a hairline
        // separates it from the command row.
        title_clock_rect_ = {};
        title_clock_scroll_ = 0.0f;
        title_clock_max_scroll_ = 0.0f;
        FillRect(dc, brStrokeDivider_.get(), 0.0f, h - 1.0f, right, 1.0f);
    }
    if (window_manager_visible_) {
        // Window management sits with the settings/theme pill, not the tabs.
        const D2D1_RECT_F manager = WindowManagerRect(right);
        DrawButton(manager, theme,
            IsHovered(vm, HitTestResult::WindowManager) ? theme.fill_hover : kTransparent,
            L"\xE7C4", L"W", theme.text, true, true);
    }
    // Settings + theme: one quiet pill with a hairline between the two, so
    // they read as app actions rather than two more caption buttons.
    const float groupTop = h * 0.5f - 18.0f * scale_;
    const float groupBottom = h * 0.5f + 18.0f * scale_;
    if (!IsHighContrast()) {
        MakeBrush(dc, WithAlpha(theme.text, vm.dark ? 0.06f : 0.045f), brFillHover_);
        FillRoundedRect(dc, brFillHover_.get(), chrome.group_left, groupTop,
                        chrome.group_right - chrome.group_left, groupBottom - groupTop, 8.0f * scale_);
    }
    MakeBrush(dc, IsHighContrast() ? theme.stroke_divider : WithAlpha(theme.text, 0.12f), brStrokeDivider_);
    FillRect(dc, brStrokeDivider_.get(), chrome.theme_left - 1.0f * scale_, h * 0.5f - 8.0f * scale_,
             1.0f * scale_, 16.0f * scale_);
    MakeBrush(dc, theme.stroke_divider, brStrokeDivider_);
    const float buttonTop = groupTop + 2.0f * scale_;
    const float buttonBottom = groupBottom - 2.0f * scale_;
    const D2D1_RECT_F settingsRc = D2D1::RectF(chrome.settings_left, buttonTop,
        chrome.settings_left + chrome.settings_w, buttonBottom);
    DrawButton(settingsRc, theme,
        IsHovered(vm, HitTestResult::SettingsButton) ? theme.fill_hover : kTransparent,
        kIconSettings, L"S", theme.text, true, true);

    const D2D1_RECT_F themeRc = D2D1::RectF(chrome.theme_left, buttonTop,
        chrome.theme_left + chrome.theme_w, buttonBottom);
    {
        // The solid half shows the current theme: right in light, left in dark.
        D2D1_MATRIX_3X2_F previous{};
        dc->GetTransform(&previous);
        if (vm.dark) {
            dc->SetTransform(D2D1::Matrix3x2F::Rotation(180.0f, D2D1::Point2F(
                (themeRc.left + themeRc.right) * 0.5f, (themeRc.top + themeRc.bottom) * 0.5f)) * previous);
        }
        DrawButton(themeRc, theme, IsHovered(vm, HitTestResult::ThemeToggle) ? theme.fill_hover : kTransparent,
            kIconTheme, L"T", theme.text, true, true);
        dc->SetTransform(previous);
    }

    // Window controls, right-aligned in Win11 order: min, max/restore, close.
    const float ctrlY = y;
    const float ctrlH = h;
    float cx = right;
    cx -= ctrlW;
    D2D1_RECT_F closeRc = D2D1::RectF(cx, ctrlY, cx + ctrlW, ctrlY + ctrlH);
    if (IsHovered(vm, HitTestResult::Close)) {
        MakeBrush(dc, theme.danger, brDanger_);
        FillRect(dc, brDanger_.get(), closeRc.left, closeRc.top, ctrlW, ctrlH);
    }
    DrawIconText(closeRc.left, closeRc.top, ctrlW, ctrlH, kIconClose, L"x",
        IsHovered(vm, HitTestResult::Close) ? HexColor(0xFFFFFF) : theme.text, 0.66f);
    cx -= ctrlW;
    D2D1_RECT_F maxRc = D2D1::RectF(cx, ctrlY, cx + ctrlW, ctrlY + ctrlH);
    if (IsHovered(vm, HitTestResult::Maximize)) {
        MakeBrush(dc, theme.fill_hover, brFillHover_);
        FillRect(dc, brFillHover_.get(), maxRc.left, maxRc.top, ctrlW, ctrlH);
    }
    DrawIconText(maxRc.left, maxRc.top, ctrlW, ctrlH,
        vm.maximized ? kIconRestore : kIconMaximize, vm.maximized ? L"[]" : L"\u25A1",
        theme.text, 0.66f);
    cx -= ctrlW;
    D2D1_RECT_F minRc = D2D1::RectF(cx, ctrlY, cx + ctrlW, ctrlY + ctrlH);
    if (IsHovered(vm, HitTestResult::Minimize)) {
        MakeBrush(dc, theme.fill_hover, brFillHover_);
        FillRect(dc, brFillHover_.get(), minRc.left, minRc.top, ctrlW, ctrlH);
    }
    DrawIconText(minRc.left, minRc.top, ctrlW, ctrlH, kIconMinimize, L"_", theme.text, 0.66f);
}

void MainRenderer::DrawTeachBubble(const WindowViewModel& vm, const D2D1_RECT_F& rect,
                                   const Theme& theme) {
    ID2D1DeviceContext* dc = compositor_->Dc();
    if (!dc) return;
    const TeachBubbleLayout t = MakeTeachBubbleLayout(rect, status_height_, scale_);
    if (t.card.right - t.card.left < 200.0f * scale_) return;
    const float r = 8.0f * scale_;
    MakeBrush(dc, theme.surface_flyout, brFillHover_);
    FillRoundedRect(dc, brFillHover_.get(), t.card.left, t.card.top,
                    t.card.right - t.card.left, t.card.bottom - t.card.top, r);
    MakeBrush(dc, WithAlpha(theme.accent, 0.55f), brStrokeCard_);
    dc->DrawRoundedRectangle(D2D1::RoundedRect(t.card, r, r), brStrokeCard_.get(), 1.0f * scale_);
    const D2D1_COLOR_F saved_bg = text_background_;
    text_background_ = BlendOver(theme.surface_flyout, theme.bg);
    DrawIconText(t.icon.left, t.icon.top, t.icon.right - t.icon.left, t.icon.bottom - t.icon.top,
                 L"\xE82F", L"!", theme.accent, 0.72f);
    painter_.DrawText(vm.teach.title, t.title, compositor_->HeaderFormat(), theme.text,
                      fluent::HorizontalAlignment::Left);
    ComPtr<IDWriteTextLayout> body;
    if (!vm.teach.body.empty() && SUCCEEDED(compositor_->DwriteFactory()->CreateTextLayout(
            vm.teach.body.c_str(), static_cast<UINT32>(vm.teach.body.size()), compositor_->SmallFormat(),
            t.body.right - t.body.left, t.body.bottom - t.body.top, &body))) {
        body->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        body->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        body->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        MakeBrush(dc, theme.text_secondary, brTextSecondary_);
        dc->DrawTextLayout({t.body.left, t.body.top}, body.get(), brTextSecondary_.get(),
                           D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    fluent::ControlState closeState;
    closeState.hovered = IsHovered(vm, HitTestResult::TeachDismiss);
    painter_.DrawButton({ t.close, {}, kIconCloseSmall, fluent::ButtonKind::Transparent, closeState, true });
    fluent::ButtonSpec never;
    never.bounds = t.never;
    never.text = vm.teach.never;
    never.kind = fluent::ButtonKind::Transparent;
    never.state.hovered = IsHovered(vm, HitTestResult::TeachNever);
    painter_.DrawButton(never);
    fluent::ButtonSpec primary;
    primary.bounds = t.primary;
    primary.text = vm.teach.primary;
    primary.kind = fluent::ButtonKind::Primary;
    primary.state.hovered = IsHovered(vm, HitTestResult::TeachPrimary);
    painter_.DrawButton(primary);
    text_background_ = saved_bg;
}

void MainRenderer::DrawLayoutPreview(const WindowViewModel& vm, const D2D1_RECT_F& rect,
                                     const Theme& theme) {
    const bool hovered = vm.hover_region == static_cast<int>(HitTestResult::StatusBarLayout);
    const int hover = hovered ? std::clamp(vm.hover_control_index, 0, 4) : -1;
    if (hover != layout_preview_index_) {
        layout_preview_index_ = hover;
        layout_preview_at_ = motion_now_;
    }
    if (hover < 0) return;
    const float fade = motion::SystemAnimationsEnabled()
        ? std::clamp(static_cast<float>(motion_now_ - layout_preview_at_) / 120.0f, 0.0f, 1.0f)
        : 1.0f;
    // The pointer stops producing WM_MOUSEMOVE while it rests on a button, so
    // the fade has to ask for its next frame; otherwise the preview can stay
    // at its first (invisible) frame, which reads as "sometimes nothing".
    if (fade < 1.0f && notify_hwnd_) InvalidateRect(notify_hwnd_, nullptr, FALSE);
    if (fade <= 0.0f) return;
    auto* dc = compositor_->Dc();
    const D2D1_RECT_F area = ContentRect(rect.right, rect.bottom);
    if (area.right <= area.left || area.bottom <= area.top) return;
    const float gap = 8.0f * scale_;
    const float mid_x = (area.left + area.right) * 0.5f;
    const float mid_y = (area.top + area.bottom) * 0.5f;
    D2D1_RECT_F panes[4]{};
    int count = 1;
    switch (hover) {
    case 1:  // side by side
        panes[0] = D2D1::RectF(area.left, area.top, mid_x - gap * 0.5f, area.bottom);
        panes[1] = D2D1::RectF(mid_x + gap * 0.5f, area.top, area.right, area.bottom);
        count = 2;
        break;
    case 2:  // stacked
        panes[0] = D2D1::RectF(area.left, area.top, area.right, mid_y - gap * 0.5f);
        panes[1] = D2D1::RectF(area.left, mid_y + gap * 0.5f, area.right, area.bottom);
        count = 2;
        break;
    case 3:  // three: one left, two right
        panes[0] = D2D1::RectF(area.left, area.top, mid_x - gap * 0.5f, area.bottom);
        panes[1] = D2D1::RectF(mid_x + gap * 0.5f, area.top, area.right, mid_y - gap * 0.5f);
        panes[2] = D2D1::RectF(mid_x + gap * 0.5f, mid_y + gap * 0.5f, area.right, area.bottom);
        count = 3;
        break;
    case 4:  // four
        panes[0] = D2D1::RectF(area.left, area.top, mid_x - gap * 0.5f, mid_y - gap * 0.5f);
        panes[1] = D2D1::RectF(mid_x + gap * 0.5f, area.top, area.right, mid_y - gap * 0.5f);
        panes[2] = D2D1::RectF(area.left, mid_y + gap * 0.5f, mid_x - gap * 0.5f, area.bottom);
        panes[3] = D2D1::RectF(mid_x + gap * 0.5f, mid_y + gap * 0.5f, area.right, area.bottom);
        count = 4;
        break;
    default:
        panes[0] = area;
        break;
    }
    D2D1_COLOR_F fill = theme.accent;
    fill.a = 0.08f * fade;
    D2D1_COLOR_F line = theme.accent;
    line.a = 0.72f * fade;
    ComPtr<ID2D1SolidColorBrush> fill_brush;
    ComPtr<ID2D1SolidColorBrush> line_brush;
    dc->CreateSolidColorBrush(fill, &fill_brush);
    dc->CreateSolidColorBrush(line, &line_brush);
    const float radius = 6.0f * scale_;
    for (int i = 0; i < count; ++i) {
        const auto& pane = panes[i];
        if (fill_brush.get())
            dc->FillRoundedRectangle(D2D1::RoundedRect(pane, radius, radius), fill_brush.get());
        if (line_brush.get())
            dc->DrawRoundedRectangle(D2D1::RoundedRect(pane, radius, radius), line_brush.get(),
                                     1.5f * scale_);
    }
    const l10n::StringId label_id =
        hover == 1 ? l10n::StringId::LayoutVertical
        : hover == 2 ? l10n::StringId::LayoutHorizontal
        : hover == 3 ? l10n::StringId::LayoutThree
        : hover == 4 ? l10n::StringId::LayoutFour
                     : l10n::StringId::LayoutSingle;
    const std::wstring label = l10n::Get(label_id);
    IDWriteTextFormat* fmt = compositor_->SmallFormat();
    if (!fmt) return;
    const float text_w = MeasureTextWidth(compositor_->DwriteFactory(), fmt, label);
    const float pill_h = 24.0f * scale_;
    const float pill_w = text_w + 24.0f * scale_;
    const float pill_x = (area.left + area.right - pill_w) * 0.5f;
    const float pill_y = area.bottom - pill_h - 14.0f * scale_;
    ComPtr<ID2D1SolidColorBrush> pill_bg;
    dc->CreateSolidColorBrush(D2D1::ColorF(0.09f, 0.09f, 0.11f, 0.92f * fade), &pill_bg);
    if (pill_bg.get())
        FillRoundedRect(dc, pill_bg.get(), pill_x, pill_y, pill_w, pill_h, pill_h * 0.5f);
    ComPtr<ID2D1SolidColorBrush> pill_text;
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, fade), &pill_text);
    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    if (pill_text.get())
        DrawTextRect(dc, fmt, pill_text.get(), label, pill_x, pill_y, pill_w, pill_h);
    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
}

void MainRenderer::DrawStatusBar(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme) {
    ID2D1DeviceContext* dc = compositor_->Dc();
    IDWriteFactory2* factory = compositor_->DwriteFactory();
    IDWriteTextFormat* small_fmt = compositor_->SmallFormat();
    const StatusBarMetrics sb = MakeStatusBarMetrics(
        vm, rect, scale_, status_height_, factory, small_fmt);
    const bool centered_progress = vm.status.query_active || vm.status.task_is_update;
    float y = sb.bar.top;
    // Sits on the shared sheet painted by Render(); no own fill or top rule.
    MakeBrush(dc, theme.text_secondary, brTextSecondary_);
    const float gap = 16.0f * scale_;
    if (sb.ai_chip.right > sb.ai_chip.left) {
        // The AI chip (ai_panel_view.h): "✦ AI", what the assistant is doing,
        // and whether 鹿铃助手 is open.
        AiStatusChipView chip;
        chip.label = vm.status.ai_label;
        chip.text = vm.status.ai_text;
        chip.words = sb.ai_chip_text;
        switch (vm.status.ai_state) {
        case StatusAiState::Busy: chip.state = AiChipState::Busy; break;
        case StatusAiState::Waiting: chip.state = AiChipState::Waiting; break;
        case StatusAiState::Done: chip.state = AiChipState::Done; break;
        case StatusAiState::Error: chip.state = AiChipState::Error; break;
        case StatusAiState::Warn: chip.state = AiChipState::Warn; break;
        default: chip.state = AiChipState::Idle; break;
        }
        chip.progress = vm.status.ai_progress;
        chip.open = vm.status.ai_open;
        chip.unread = vm.status.ai_unread;
        chip.hover = IsHovered(vm, HitTestResult::StatusBarAi);
        chip.pressed = chip.hover && vm.status.ai_pressed;
        chip.dark = vm.dark;
        ai_panel_.DrawStatusChip(compositor_, theme, chip, sb.ai_chip, scale_, motion_now_);
        // 鹿铃助手 closed and done: the bubble over the chip (.peek).
        ai_panel_.DrawPeek(compositor_, vm.ai_panel, theme, sb.ai_chip, scale_, motion_now_);
    }
    const float statusLimit = centered_progress ? std::min(rect.right * 0.30f, sb.task.left - gap) : rect.right * 0.30f;
    const std::wstring status_text = path::FriendlyPathText(vm.status.status_text);
    const float statusWidth = std::min(std::max(0.0f, statusLimit - sb.content_left),
        MeasureTextWidth(factory, small_fmt, status_text));
    DrawTextEndEllipsis(dc, factory, small_fmt, brTextSecondary_.get(), status_text,
        sb.content_left, y, statusWidth, status_height_);
    const float selectionLeft = sb.content_left + statusWidth + gap;
    const bool hasTask = vm.status.query_active || !vm.status.task_text.empty() || vm.status.task_progress >= 0.0f;
    const float selectionRight = hasTask ? sb.task.left - gap : rect.right - sb.right_reserved - gap;
    DrawTextEndEllipsis(dc, factory, small_fmt, brTextSecondary_.get(), vm.status.selection_text,
        selectionLeft, y, std::max(0.0f, selectionRight - selectionLeft), status_height_);

    const float rightReserved = sb.right_reserved;
    if (vm.status.query_cancellable) {
        DrawButton(sb.cancel_search, theme,
            IsHovered(vm, HitTestResult::StatusBarCancelSearch) ? theme.fill_hover : kTransparent,
            kIconCloseSmall, L"×", theme.text_secondary, true, true, 0.62f);
    }
    if (!centered_progress && !vm.status.performance_text.empty()) {
        const std::wstring& perfText = rect.right < 1100.0f * scale_
            ? vm.status.performance_compact_text : vm.status.performance_text;
        const float perfWidth = std::min({rect.right * 0.50f,
            MeasureTextWidth(factory, small_fmt, perfText) + 16.0f * scale_,
            std::max(0.0f, rightReserved - sb.pad)});
        small_fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        MakeBrush(dc, theme.text_secondary, brTextSecondary_);
        DrawTextRect(dc, small_fmt, brTextSecondary_.get(), perfText,
            rect.right - rightReserved, y, perfWidth, status_height_);
        small_fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    } else if (!centered_progress && !vm.status.hint_text.empty()) {
        const float cancelWidth = vm.status.query_cancellable ? sb.cancel_search.right - sb.cancel_search.left + 8.0f * scale_ : 0.0f;
        const bool hasAction = sb.hint_action.right > sb.hint_action.left;
        const float actionWidth = hasAction ? sb.hint_action.right - sb.hint_action.left + 8.0f * scale_ : 0.0f;
        const float hintWidth = std::max(0.0f, rightReserved - sb.pad - cancelWidth - actionWidth);
        // Left-aligned and ellipsized: a trailing-aligned layout can spill into
        // the action chip when the text renderer measures differently.
        DrawTextEndEllipsis(dc, factory, small_fmt, brTextSecondary_.get(),
                            vm.status.hint_text, rect.right - rightReserved, y, hintWidth,
                            status_height_);
        if (hasAction) {
            // A soft accent chip: it reads as "you can click this", not as a warning.
            const auto& a = sb.hint_action;
            auto fill = theme.accent;
            fill.a = IsHovered(vm, HitTestResult::StatusHintAction) ? 0.26f : 0.14f;
            MakeBrush(dc, fill, brFillHover_);
            FillRoundedRect(dc, brFillHover_.get(), a.left, a.top, a.right - a.left, a.bottom - a.top, 5.0f * scale_);
            MakeBrush(dc, theme.accent, brAccentText_);
            small_fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            DrawTextRect(dc, small_fmt, brAccentText_.get(), vm.status.hint_action_text,
                a.left, y, a.right - a.left, status_height_);
            small_fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        }
    }

    // Query/update activity shares the compact status area with operation summaries.
    const float taskX = sb.task.left;
    const float taskRight = sb.task.right;
    if (centered_progress) {
        const auto& progress_text = vm.status.query_active ? vm.status.query_text : vm.status.task_text;
        const float progress_value = vm.status.query_active ? vm.status.query_progress : vm.status.task_progress / 100.0f;
        const float taskWidth=std::max(0.0f,taskRight-taskX);
        const float trackWidth=std::min(100*scale_,taskWidth*0.30f);
        const float queryGap=std::min(8*scale_,taskWidth-trackWidth);
        const float textWidth=std::min(MeasureTextWidth(factory,small_fmt,progress_text),
            std::max(0.0f,taskWidth-trackWidth-queryGap));
        const float trackX=taskRight-trackWidth;
        const float textX=std::max(taskX,trackX-queryGap-textWidth);
        MakeBrush(dc,theme.accent,brAccentText_);
        DrawTextEndEllipsis(dc,factory,small_fmt,brAccentText_.get(),progress_text,
            textX,y,textWidth,status_height_);
        fluent::ProgressSpec progress;
        progress.bounds=D2D1::RectF(trackX,y,std::min(taskRight,trackX+trackWidth),y+status_height_);
        progress.value=std::clamp(progress_value,0.0f,1.0f);
        progress.indeterminate=progress_value<0.0f;
        progress.animation_progress=static_cast<float>(GetTickCount64()%1952)/1952.0f;
        painter_.DrawProgressBar(progress);
    } else if (!vm.status.task_text.empty() || vm.status.task_progress >= 0.0f ||
               vm.status.task_active) {
        DrawTaskPill(vm, D2D1::RectF(taskX, y, taskRight, y + status_height_), theme);
    } else {
        task_pill_was_active_ = false;
        task_pill_spinning_ = false;
        task_pill_done_at_ = 0;
    }

    // Layout buttons: single / side by side / stacked / three / four. The
    // toolbar keeps its own split button; this is the far-right shortcut.
    constexpr PaneHeaderIcon kLayoutIcons[] = {
        PaneHeaderIcon::SplitSingle, PaneHeaderIcon::Split, PaneHeaderIcon::SplitStacked,
        PaneHeaderIcon::SplitThree, PaneHeaderIcon::SplitFour};
    const int preset = std::clamp(vm.layout_preset, 0, 4);
    for (int i = 0; i < 5; ++i) {
        const auto& rc = sb.layout[i];
        if (rc.right <= rc.left) continue;
        if (IsHovered(vm, HitTestResult::StatusBarLayout, i)) {
            MakeBrush(dc, theme.fill_hover, brFillHover_);
            FillRoundedRect(dc, brFillHover_.get(), rc.left, rc.top, rc.right - rc.left,
                            rc.bottom - rc.top, theme.radius_control * scale_);
        }
        DrawPaneHeaderIcon(rc, kLayoutIcons[i],
                           i == preset ? theme.accent : theme.text_secondary);
    }
}

namespace {
// Clockwise arc starting at start_deg (0 = 12 o'clock).
void DrawRingArc(ID2D1DeviceContext* dc, ID2D1Brush* brush, D2D1_POINT_2F c, float r,
                 float start_deg, float sweep_deg, float stroke) {
    if (!dc || !brush || sweep_deg <= 0.5f) return;
    if (sweep_deg >= 359.5f) {
        dc->DrawEllipse(D2D1::Ellipse(c, r, r), brush, stroke);
        return;
    }
    ComPtr<ID2D1Factory> factory;
    dc->GetFactory(&factory);
    ComPtr<ID2D1PathGeometry> geometry;
    if (!factory.get() || FAILED(factory->CreatePathGeometry(&geometry))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geometry->Open(&sink))) return;
    auto at = [&](float deg) {
        const float a = (deg - 90.0f) * 3.14159265f / 180.0f;
        return D2D1::Point2F(c.x + r * std::cos(a), c.y + r * std::sin(a));
    };
    sink->BeginFigure(at(start_deg), D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddArc(D2D1::ArcSegment(at(start_deg + sweep_deg), D2D1::SizeF(r, r), 0.0f,
        D2D1_SWEEP_DIRECTION_CLOCKWISE,
        sweep_deg > 180.0f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if (FAILED(sink->Close())) return;
    ID2D1StrokeStyle* style = nullptr;
    dc->DrawGeometry(geometry.get(), brush, stroke, style);
}
} // namespace

void MainRenderer::DrawTaskPill(const WindowViewModel& vm, const D2D1_RECT_F& area,
                                const Theme& theme) {
    ID2D1DeviceContext* dc = compositor_->Dc();
    IDWriteFactory2* factory = compositor_->DwriteFactory();
    IDWriteTextFormat* fmt = compositor_->SmallFormat();
    const ULONGLONG now = GetTickCount64();
    const bool active = vm.status.task_active;
    // Edge-detect completion: running -> finished without error shows the check.
    if (active) {
        task_pill_was_active_ = true;
        task_pill_done_at_ = 0;
    } else if (task_pill_was_active_) {
        task_pill_was_active_ = false;
        task_pill_done_at_ = vm.status.task_failed ? 0 : now;
        task_pill_animate_ = motion::SystemAnimationsEnabled();
    }
    float strength = active ? 1.0f : 0.0f;   // capsule background opacity
    bool done = false;
    if (!active && task_pill_done_at_ != 0) {
        const ULONGLONG age = now - task_pill_done_at_;
        if (age < kTaskPillDoneMs) {
            done = true;
            strength = 1.0f;
        } else if (task_pill_animate_ && age < kTaskPillDoneMs + kTaskPillFadeMs) {
            done = true;
            strength = 1.0f - motion::EaseOutCubic(
                static_cast<float>(age - kTaskPillDoneMs) / static_cast<float>(kTaskPillFadeMs));
        } else {
            task_pill_done_at_ = 0;
        }
    }
    const bool indeterminate = active && vm.status.task_progress < 0.0f;
    task_pill_spinning_ = indeterminate;

    const std::wstring& text = vm.status.task_text;
    const float area_w = std::max(0.0f, area.right - area.left);
    const float cy = (area.top + area.bottom) * 0.5f;
    const float pill_h = std::min(area.bottom - area.top - 4.0f * scale_, 22.0f * scale_);
    // The capsule collapses with its fade, so the text slides home instead of jumping.
    const float ring_d = 12.0f * scale_ * (active ? 1.0f : done ? strength : 0.0f);
    const float pad_l = 7.0f * scale_ * strength;
    const float pad_r = 10.0f * scale_ * strength;
    const float gap = 6.0f * scale_ * (active ? 1.0f : done ? strength : 0.0f);
    const float text_w = text.empty() ? 0.0f : MeasureTextWidth(factory, fmt, text);
    const float pill_w = std::min(area_w, pad_l + ring_d + gap + text_w + pad_r + 1.0f);
    const D2D1_RECT_F pill = D2D1::RectF(area.right - pill_w, cy - pill_h * 0.5f,
                                         area.right, cy + pill_h * 0.5f);
    const bool hovered = IsHovered(vm, HitTestResult::StatusBarTask);

    if (strength > 0.0f) {
        D2D1_COLOR_F fill = done ? theme.accent : theme.text;
        fill.a = done ? (vm.dark ? 0.24f : 0.14f) * strength
                      : (hovered ? (vm.dark ? 0.12f : 0.08f) : (vm.dark ? 0.07f : 0.045f));
        ComPtr<ID2D1SolidColorBrush> fill_brush;
        dc->CreateSolidColorBrush(fill, &fill_brush);
        if (fill_brush.get())
            FillRoundedRect(dc, fill_brush.get(), pill.left, pill.top, pill_w, pill_h, pill_h * 0.5f);
    }
    float text_x = pill.left + pad_l;
    if (ring_d > 0.5f) {
        const D2D1_POINT_2F c = D2D1::Point2F(pill.left + pad_l + ring_d * 0.5f, cy);
        const float r = ring_d * 0.5f - 1.0f * scale_;
        const float stroke = 1.75f * scale_;
        if (done) {
            D2D1_COLOR_F accent = theme.accent;
            accent.a = std::max(strength, 0.0f);
            DrawIconText(c.x - ring_d * 0.5f - 2.0f * scale_, cy - ring_d * 0.5f - 2.0f * scale_,
                         ring_d + 4.0f * scale_, ring_d + 4.0f * scale_,
                         L"\xE73E", L"\u2713", accent, 0.82f);
        } else {
            D2D1_COLOR_F track = theme.text;
            track.a = vm.dark ? 0.20f : 0.16f;
            ComPtr<ID2D1SolidColorBrush> track_brush;
            dc->CreateSolidColorBrush(track, &track_brush);
            if (track_brush.get()) dc->DrawEllipse(D2D1::Ellipse(c, r, r), track_brush.get(), stroke);
            MakeBrush(dc, theme.accent, brAccent_);
            if (indeterminate) {
                const float spin = static_cast<float>(now % 1000) * 0.36f;
                DrawRingArc(dc, brAccent_.get(), c, r, spin, 90.0f, stroke);
            } else {
                const float value = std::clamp(vm.status.task_progress / 100.0f, 0.0f, 1.0f);
                DrawRingArc(dc, brAccent_.get(), c, r, 0.0f, std::max(value * 360.0f, 12.0f), stroke);
            }
        }
        text_x += ring_d + gap;
    }
    if (!text.empty()) {
        D2D1_COLOR_F color = theme.accent;
        if (vm.status.task_failed && !active) color = theme.text_secondary;
        MakeBrush(dc, color, brAccentText_);
        DrawTextEndEllipsis(dc, factory, fmt, brAccentText_.get(), text, text_x, area.top,
                            std::max(0.0f, area.right - text_x - pad_r + 1.0f), status_height_);
    }
}

MainRenderer::TabStripMetrics MainRenderer::ComputeTabStrip(
    const WindowViewModel& vm, float window_w) const {
    TabStripMetrics m;

    // The docked assistant lives below the title bar; its column must not push
    // the window tabs to the right.
    m.x0 = EffectiveSidebarWidth(window_w) - AiDockWidth(window_w) + margin_;
    float tabsRight = (vm.settings_show_title_clock && TitleClockVisible(window_w, scale_))
        ? TitleClockBounds(window_w, title_bar_height_, scale_,
                           window_manager_visible_ ? 36.0f * scale_ : 0.0f).left -
              kTitleClockGapDip * scale_
        : MakeTitleChrome(window_w, scale_, title_bar_height_).settings_left - 8.0f * scale_;
    // Without a clock card the window button still needs its slot.
    if (!vm.settings_show_title_clock || !TitleClockVisible(window_w, scale_)) {
        if (window_manager_visible_) tabsRight -= 36.0f * scale_;
    }

    // Group chips: one at the start of each consecutive same-group run. Their
    // widths come out of the strip budget before tabs are sized; positions
    // are resolved in the second pass once the tab pitch is known.
    const float chipGap = 4.0f * scale_;
    float chipsTotal = 0.0f;
    IDWriteTextFormat* chipFmt = compositor_ ? compositor_->SmallFormat() : nullptr;
    for (size_t i = 0; i < vm.tabs.size(); ++i) {
        const int g = vm.tabs[i].group;
        const bool runStart = g >= 0 && (i == 0 || vm.tabs[i - 1].group != g);
        if (!runStart) continue;
        float cw = 8.0f * scale_; // unnamed group: slim color bar
        if (g < static_cast<int>(vm.tab_groups.size()) &&
            !vm.tab_groups[static_cast<size_t>(g)].name.empty()) {
            const float tw = std::min(88.0f * scale_,
                MeasureTextWidth(compositor_->DwriteFactory(), chipFmt,
                                 vm.tab_groups[static_cast<size_t>(g)].name));
            cw = tw + 16.0f * scale_; // Edge-style block: text + side padding
        }
        TabStripMetrics::Chip chip;
        chip.width = cw;
        chip.group = g;
        chipsTotal += cw + chipGap;
        m.chips.push_back(chip);
    }
    m.extra.assign(vm.tabs.size(), 0.0f);

    const float newW = 32.0f * scale_;
    const float available = std::max(0.0f, tabsRight - m.x0 - 36.0f * scale_ - chipsTotal);
    size_t visibleCount = 0;
    size_t pinnedCount = 0; // visible pinned tabs get a fixed narrow slot
    for (size_t i = 0; i < vm.tabs.size(); ++i) {
        const auto& t = vm.tabs[i];
        if (t.hidden) continue;
        if (t.pinned) ++pinnedCount; else ++visibleCount;
        if (t.active && !t.pinned) m.active = static_cast<int>(i);
    }
    const float pinnedW = (vm.show_pinned_tab_names ? kTabPinnedNamedW : kTabPinnedW) * scale_;
    m.pinned_w = pinnedW;
    const float pinnedTotal = static_cast<float>(pinnedCount) * (pinnedW + control_gap_);
    const float spare = std::max(0.0f, available - pinnedTotal);
    const float minW = kTabMinW * scale_;
    const float normalW = visibleCount == 0 ? 0.0f
        : spare / static_cast<float>(visibleCount) - control_gap_;
    if (tab_freeze_w_ > 0.0f && visibleCount > 0 && visibleCount <= tab_freeze_count_ &&
        static_cast<float>(visibleCount) * (tab_freeze_w_ + control_gap_) +
            (m.active >= 0 ? tab_freeze_active_w_ - tab_freeze_w_ : 0.0f) <= spare + 0.5f) {
        // Recently closed: keep the widths the pointer was aiming at.
        m.w = tab_freeze_w_;
        m.active_w = tab_freeze_active_w_;
        m.compact = tab_freeze_compact_;
    } else if (visibleCount == 0 || normalW >= minW) {
        m.w = visibleCount == 0 ? 0.0f : std::min(kTabMaxW * scale_, normalW);
        m.active_w = m.w;
    } else {
        // Too many tabs for their minimum width: every tab keeps a readable
        // slot and the strip scrolls, instead of squeezing them thinner.
        m.compact = false;
        m.overflow = true;
        m.w = minW;
        m.active_w = minW;
    }
    if (m.active < 0) m.active_w = m.w;
    m.y = 4.0f * scale_;
    m.h = title_bar_height_ - 8.0f * scale_;
    m.pitch = m.w + control_gap_;
    const float stripLeft = m.x0;
    if (m.overflow) {
        m.arrow_w = kTabScrollArrowW * scale_;
        m.view_left = stripLeft + m.arrow_w;
        m.view_right = std::max(m.view_left, tabsRight - newW - 4.0f * scale_ - m.arrow_w);
        m.x0 = m.view_left;
    }

    // Final pass: per-tab extra offset + definitive chip positions. Collapsed
    // members contribute zero width (chip stays visible at the fold point);
    // pinned tabs use the fixed narrow slot, the active tab its own width.
    float acc = 0.0f;
    size_t chipIdx = 0;
    for (size_t i = 0; i < vm.tabs.size(); ++i) {
        const int g = vm.tabs[i].group;
        const bool runStart = g >= 0 && (i == 0 || vm.tabs[i - 1].group != g);
        if (runStart && chipIdx < m.chips.size()) {
            TabStripMetrics::Chip& chip = m.chips[chipIdx++];
            chip.left = m.x0 + static_cast<float>(i) * m.pitch + acc;
            acc += chip.width + chipGap;
        }
        m.extra[i] = acc;
        if (vm.tabs[i].hidden) acc -= m.pitch;
        else if (vm.tabs[i].pinned) acc += pinnedW - m.w;
        else if (static_cast<int>(i) == m.active) acc += m.active_w - m.w;
    }
    m.end_x = m.x0 + chipsTotal + static_cast<float>(pinnedCount) *
        (pinnedW + control_gap_) + static_cast<float>(visibleCount) * m.pitch +
        (m.active >= 0 ? m.active_w - m.w : 0.0f);
    if (m.overflow) {
        const float view = m.view_right - m.view_left;
        m.max_scroll = std::max(0.0f, m.end_x - control_gap_ - m.view_left - view);
        if (m.active >= 0 && m.active != tab_scroll_active_) {
            // A newly active tab (click, keyboard, new tab) scrolls into view.
            const size_t a = static_cast<size_t>(m.active);
            const float left = static_cast<float>(a) * m.pitch + m.extra[a];
            const float margin = std::min(m.w, view * 0.25f);
            if (left - margin < tab_scroll_) tab_scroll_ = left - margin;
            if (left + m.active_w + margin > tab_scroll_ + view) tab_scroll_ = left + m.active_w + margin - view;
        }
        tab_scroll_ = std::clamp(tab_scroll_, 0.0f, m.max_scroll);
        m.scroll = tab_scroll_;
        m.x0 -= m.scroll;
        m.end_x -= m.scroll;
        for (auto& chip : m.chips) chip.left -= m.scroll;
        m.new_x = tabsRight - newW;
    } else {
        tab_scroll_ = 0.0f;
        m.new_x = m.end_x;
    }
    tab_scroll_active_ = m.active;
    return m;
}

bool MainRenderer::ScrollTabStrip(const WindowViewModel& vm, float window_w, float x, float y,
                                  float steps) {
    if (vertical_tabs_ || y < 0.0f || y >= title_bar_height_) return false;
    const TabStripMetrics m = ComputeTabStrip(vm, window_w);
    if (!m.overflow || x < m.view_left - m.arrow_w || x >= m.view_right + m.arrow_w) return false;
    tab_scroll_ = std::clamp(tab_scroll_ - steps * 2.0f * m.pitch, 0.0f, m.max_scroll);
    return true;
}

void MainRenderer::ScrollTabStripPage(const WindowViewModel& vm, float window_w, int direction) {
    const TabStripMetrics m = ComputeTabStrip(vm, window_w);
    if (!m.overflow) return;
    const float page = std::max(m.pitch, (m.view_right - m.view_left) * 0.6f);
    tab_scroll_ = std::clamp(tab_scroll_ + static_cast<float>(direction) * page, 0.0f, m.max_scroll);
}

void MainRenderer::FreezeTabWidths(const WindowViewModel& vm, float window_w) {
    tab_freeze_w_ = 0.0f;
    const TabStripMetrics m = ComputeTabStrip(vm, window_w);
    // Scrolling strips already keep their geometry; tabs at full width
    // simply grow back.
    if (m.overflow || m.w <= 0.0f || m.w >= kTabMaxW * scale_ - 0.5f) return;
    size_t count = 0;
    for (const auto& t : vm.tabs) if (!t.hidden && !t.pinned) ++count;
    tab_freeze_w_ = m.w;
    tab_freeze_active_w_ = m.active_w;
    tab_freeze_compact_ = m.compact;
    tab_freeze_count_ = count;
}

bool MainRenderer::ReleaseTabWidths() {
    if (tab_freeze_w_ <= 0.0f) return false;
    tab_freeze_w_ = 0.0f;
    return true;
}

} // namespace luling::ui