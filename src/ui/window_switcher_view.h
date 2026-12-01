#pragma once
// window_switcher_view.h — The Ctrl+` window switcher drawn over the window it
// was opened in: a dimmed backdrop and one card per Luling window, most
// recent first, with the window's color dot and name, its active folder, tab
// count and first tabs. The selected card is highlighted. The app
// (app/window_switcher_ui.h) owns the selection and forwards input while it
// is open; this class only lays out, draws and hit-tests.
#include <d2d1_1.h>
#include <dwrite.h>
#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

#include "ui_motion.h"

namespace luling::ui {

struct Theme;

struct WindowSwitcherCard {
    std::wstring name;                 // window name
    uint32_t rgb = 0x60A5FA;           // window color
    std::wstring folder;               // active tab's folder
    std::wstring tab_count;            // "3 个标签页"
    std::vector<std::wstring> tabs;    // first few tab titles
    int active_tab = -1;               // index into tabs; drawn stronger
};

struct WindowSwitcherData {
    std::vector<WindowSwitcherCard> cards;
    int selected = 0;
    std::wstring hint;
};

// Measured pixel width of `s` in `f` (not collapsed; empty when unavailable).
float SwitcherMeasureText(IDWriteFactory* dwrite, IDWriteTextFormat* f, const std::wstring& s);
// `path` cut to `width` from the front ("...\Luling\src" with Windows
// separators), keeping whole folder names while it can.
std::wstring FitPathTail(IDWriteFactory* dwrite, IDWriteTextFormat* f, const std::wstring& path, float width);

class WindowSwitcherView {
public:
    ~WindowSwitcherView();
    // Shows (or refreshes) the switcher; client = window client rect (px).
    // host = the window it is drawn in, asked for frames while it animates.
    void Show(WindowSwitcherData data, const D2D1_RECT_F& client, float scale, HWND host = nullptr);
    // Starts the close fade; input stops at once (HitCard/Contains say no).
    void Hide() noexcept;
    // True while drawn, including the close fade.
    bool IsOpen() const noexcept { return open_ || closing_; }
    // Card under the pointer for the hover plate; true when it changed.
    bool SetHover(int card) noexcept;
    // Card under the point (index into data.cards), or -1.
    int HitCard(float x, float y) const noexcept;
    bool Contains(float x, float y) const noexcept;
    void Draw(ID2D1DeviceContext* dc, IDWriteFactory* dwrite, IDWriteTextFormat* base_format, const Theme& theme);

private:
    void Layout();
    void EnsureFormats(IDWriteFactory* dwrite, IDWriteTextFormat* base_format);
    void ReleaseFormats();
    void RequestFrame() const noexcept;

    WindowSwitcherData data_;
    D2D1_RECT_F client_{};
    D2D1_RECT_F panel_{};
    std::vector<D2D1_RECT_F> card_rects_;  // per card; empty rect = scrolled out
    float scale_ = 1.0f;
    bool open_ = false;
    IDWriteTextFormat* f_name_ = nullptr;
    IDWriteTextFormat* f_small_ = nullptr;
    IDWriteTextFormat* f_hint_ = nullptr;
    float format_scale_ = 0.0f;

    HWND host_ = nullptr;
    bool closing_ = false;
    bool animations_ = true;
    int hover_ = -1;
    uint64_t open_at_ = 0;
    uint64_t close_at_ = 0;
    uint64_t last_draw_ = 0;
    uint64_t frame_ = 0;
    uint64_t context_ = 0;      // new per opening: glides do not start from the last one
    float hover_alpha_ = 0.0f;
    D2D1_RECT_F plate_target_{};
    motion::RectMotion ring_;
    motion::RectMotion plate_;
};

}  // namespace luling::ui
