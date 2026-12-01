#pragma once

#include <d2d1.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace luling::ui {

enum class ViewMode : unsigned char {
    ExtraLargeIcons,
    LargeIcons,
    MediumIcons,
    SmallIcons,
    List,
    Details,
    Tiles,
    Content,
};

const wchar_t* ViewModeName(ViewMode mode) noexcept;
ViewMode ParseViewMode(const std::wstring& value) noexcept;
int ViewModeIndex(ViewMode mode) noexcept;
ViewMode ViewModeFromIndex(int index) noexcept;
bool ShowsColumnHeader(ViewMode mode) noexcept;
bool UsesThumbnails(ViewMode mode) noexcept;
bool ShowsFolderSize(ViewMode mode) noexcept;
// Views whose rows take a leading selection checkbox.
bool ShowsRowCheckbox(ViewMode mode) noexcept;
// Icon grids put the same checkbox on the icon's top-left corner instead.
bool ShowsGridCheckbox(ViewMode mode) noexcept;

// Leading gutter a checkbox row view reserves, and the box inside a row.
// Wide enough to leave a visible gap before an inline-tree chevron.
inline constexpr float kCheckboxGutterDip = 28.0f;
inline constexpr float kCheckboxSizeDip = 16.0f;
// Sits in the reserved gutter at a fixed offset from the row cell. Deriving it
// from the icon moved it with an inline-tree indent and onto the chevron.
inline D2D1_RECT_F RowCheckboxRect(const D2D1_RECT_F& cell, float scale) noexcept {
    const float size = kCheckboxSizeDip * scale;
    const float top = (cell.top + cell.bottom - size) * 0.5f;
    const float right = cell.left - 12.0f * scale;
    return D2D1::RectF(right - size, top, right, top + size);
}
inline D2D1_RECT_F GridCheckboxRect(const D2D1_RECT_F& icon, float scale) noexcept {
    const float size = kCheckboxSizeDip * scale;
    return D2D1::RectF(icon.left + 2.0f * scale, icon.top + 2.0f * scale,
                       icon.left + 2.0f * scale + size, icon.top + 2.0f * scale + size);
}

// Reserve a marquee gutter before the name and before the scrollbar.
D2D1_RECT_F DetailsContentRect(D2D1_RECT_F bounds, float scale) noexcept;

// "Group by" (details view): contiguous view rows [first, first + count)
// shown under one header. Groups cover every row, in display order.
struct ListGroup {
    int first = 0;
    int count = 0;
    int rank = 0;
    int sample = -1;        // source index of the group's first entry (labels)
    uint64_t bytes = 0;     // file bytes in the group
    std::wstring key;       // stable identity for collapse state
    bool collapsed = false;
    std::wstring label;     // tag groups: tag name (empty = untagged)
    uint32_t color_rgb = 0; // tag groups: tag color
};
using ListGroups = std::vector<ListGroup>;

constexpr float kGroupHeaderDip = 34.0f;

// Photo wall: justified rows of one height, each item as wide as its aspect
// ratio makes it. Built once per width / size / aspect change, O(n); the
// layout then finds rows by binary search. Content coordinates.
struct WallRows {
    std::vector<int> row_first;  // first view index of each row; back() == item count
    std::vector<float> row_top;  // y of each row
    std::vector<float> row_h;
    std::vector<float> x;        // per view index
    std::vector<float> w;
    float content_height = 0.0f;
    size_t RowCount() const noexcept { return row_top.size(); }
    int RowOf(int view_index) const noexcept;
    // Row whose band [top, top + h + gap) holds y; -1 above the first row.
    int RowAtY(float y) const noexcept;
};
// aspects: width / height per view index (<= 0 = not known yet: 4:3). Rows
// aim at row_px; a full row shrinks a little to fill the width exactly, the
// last one keeps row_px unless filling it stretches less than 1.25x.
WallRows BuildWallRows(const std::vector<float>& aspects, float width, float row_px,
                       float scale, const std::atomic<uint64_t>* generation = nullptr,
                       uint64_t expected = 0);

// The select action is only offered when the header has room for it.
inline bool GroupSelectVisible(const D2D1_RECT_F& content, float scale) noexcept {
    return content.right - content.left >= 320.0f * scale;
}

// Hover action "select this group", right-aligned inside a header.
inline D2D1_RECT_F GroupSelectRect(const D2D1_RECT_F& header, float scale) noexcept {
    const float right = header.right - 10.0f * scale;
    return D2D1_RECT_F{right - 84.0f * scale, header.top + 5.0f * scale,
                       right, header.bottom - 5.0f * scale};
}

struct ViewLayoutMetrics {
    float cell_width = 0.0f;
    float cell_height = 0.0f;
    float icon_size = 0.0f;
    int columns = 1;
    int rows_per_column = 1;
    bool column_major = false;
};

// Pure, O(1) virtual geometry. Coordinates returned by ItemRect are in the
// same pixel space as viewport; no per-item state is allocated.
class ViewLayout {
public:
    ViewLayout(ViewMode mode, D2D1_RECT_F viewport, size_t item_count,
               float scroll_x, float scroll_y, float scale,
               float row_height_dip = 0.0f, // >0: Details-mode row height override
               const ListGroups* groups = nullptr, // single-column views only
               const WallRows* wall = nullptr); // icon grids: photo wall rows

    ViewMode Mode() const noexcept { return mode_; }
    const ViewLayoutMetrics& Metrics() const noexcept { return metrics_; }
    float ContentWidth() const noexcept { return content_width_; }
    float ContentHeight() const noexcept { return content_height_; }
    float MaxScrollX() const noexcept;
    float MaxScrollY() const noexcept;
    D2D1_RECT_F ItemRect(int view_index) const noexcept;
    D2D1_RECT_F IconRect(int view_index) const noexcept;
    D2D1_RECT_F NameRect(int view_index) const noexcept;
    D2D1_RECT_F FolderSizeRect(int view_index) const noexcept;
    int HitTest(float x, float y) const noexcept;
    std::pair<int, int> VisibleRange() const noexcept;
    int MoveIndex(int current, int dx, int dy) const noexcept;
    int PageDelta() const noexcept;
    // Group headers (empty unless grouped): header g in viewport pixels.
    bool Grouped() const noexcept { return groups_ != nullptr; }
    int GroupCount() const noexcept;
    D2D1_RECT_F HeaderRect(int group) const noexcept;
    int HeaderHitTest(float x, float y) const noexcept;
    int GroupOfIndex(int view_index) const noexcept;
    // Group whose band covers the top edge of the viewport (sticky header).
    int GroupAtTop() const noexcept;
    float HeaderHeight() const noexcept { return header_h_; }
    // Group whose header is pinned at the viewport top because its own header
    // scrolled away; the next header pushes it up. -1 when nothing is pinned.
    int StickyHeader(D2D1_RECT_F* out) const noexcept;

private:
    int GroupAtY(float local_y) const noexcept;
    int VisibleOrdinal(int index) const noexcept;
    int IndexFromOrdinal(int ordinal) const noexcept;
    ViewMode mode_ = ViewMode::Details;
    D2D1_RECT_F viewport_{};
    size_t count_ = 0;
    float scroll_x_ = 0.0f;
    float scroll_y_ = 0.0f;
    float scale_ = 1.0f;
    ViewLayoutMetrics metrics_{};
    float content_width_ = 0.0f;
    float content_height_ = 0.0f;
    const ListGroups* groups_ = nullptr;
    const WallRows* wall_ = nullptr;
    std::vector<float> group_top_;   // content-space y of each header
    float header_h_ = 0.0f;
    int visible_rows_ = 0;           // rows outside collapsed groups
};

} // namespace luling::ui
