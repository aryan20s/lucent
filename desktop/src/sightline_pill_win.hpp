#pragma once

#include "layered_overlay_win.hpp"

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <cstdint>
#include <functional>
#include <string>

namespace lucent::win {

// Ultra-minimal 1-line translucent Corner Sightline Pill (never steals focus).
// Auto-sizes to its content; spring entrance (Scale Pop + Drop) and Slide-to-Edge fade exit.
class SightlinePillWindow final : public LayeredOverlay {
public:
    SightlinePillWindow() = default;
    ~SightlinePillWindow() override;

    bool create(HINSTANCE hInstance, ID2D1Factory* d2d, IDWriteFactory* dwrite, std::function<void()> on_click);
    void destroy();
    void set_visible(bool visible, bool immediate = false);
    // Windows can drop a topmost window behind normal ones and leave its topmost style set.
    // Raises the shown pill again when that happened, without taking focus; otherwise moves nothing.
    void keep_on_top();
    void update_content(const std::wstring& title, const std::wstring& timing, bool is_active, bool is_running);
    D2D1_RECT_F pill_rect_dip() const noexcept;

private:
    LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp) override;
    void repaint() override { render_layered(); }
    void remeasure_layout();
    void position_corner();
    bool behind_normal_window() const noexcept;
    void step_animation();
    void render_layered();
    void draw_pill(ID2D1RenderTarget* rt);

    IDWriteFactory* dwrite_ = nullptr;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_title_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_timing_;

    std::function<void()> on_click_;
    std::wstring title_;
    std::wstring timing_;
    bool is_active_ = false;
    bool is_running_ = false;
    bool want_visible_ = false;
    bool window_shown_ = false;

    float pill_w_dip_ = 160.0f;
    float timing_w_dip_ = 48.0f;
    int px_w_ = 208;
    int px_h_ = 62;
    POINT pos_{0, 0};
};
} // namespace lucent::win
