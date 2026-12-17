#pragma once

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <cstdint>
#include <functional>
#include <string>

namespace lucent::win {

// Ultra-minimal 1-line translucent Corner Sightline Pill (never steals focus).
// Auto-sizes dynamically to content width, uses UpdateLayeredWindow + premultiplied ARGB Direct2D
// with macOS Crisp spring entrance (Scale Pop + Drop) and Slide-to-Edge fade exit.
class SightlinePillWindow {
public:
    SightlinePillWindow() = default;
    ~SightlinePillWindow();

    bool create(HINSTANCE hInstance, ID2D1Factory* d2d, IDWriteFactory* dwrite, std::function<void()> on_click);
    void destroy();
    void set_visible(bool visible, bool immediate = false);
    void update_content(const std::wstring& title, const std::wstring& timing, bool is_active, bool is_running);
    HWND hwnd() const noexcept { return hwnd_; }
    D2D1_RECT_F pill_rect_dip() const noexcept;
    float dpi_scale() const noexcept { return dpi_ / 96.0f; }

private:
    enum class AnimPhase : int { Idle = 0, In = 1, Out = 2 };

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp);
    void remeasure_layout();
    void position_corner();
    void step_animation();
    void render_layered();
    bool animations_enabled() const noexcept;

    HWND hwnd_ = nullptr;
    ID2D1Factory* d2d_ = nullptr;
    IDWriteFactory* dwrite_ = nullptr;
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> dc_rt_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_title_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_timing_;

    std::function<void()> on_click_;
    std::wstring title_;
    std::wstring timing_;
    bool is_active_ = false;
    bool is_running_ = false;
    bool want_visible_ = false;
    bool window_shown_ = false;

    float dpi_ = 96.0f;
    float pill_w_dip_ = 160.0f;
    float timing_w_dip_ = 48.0f;
    int px_w_ = 208;
    int px_h_ = 62;
    POINT pos_{0, 0};

    // macOS Crisp spring state (response=0.33s, damping=0.76)
    AnimPhase anim_phase_ = AnimPhase::Idle;
    float anim_p_ = 0.0f;
    float anim_v_ = 0.0f;
    float anim_t_ = 0.0f;
    float anim_opacity_ = 0.0f;
    int64_t qpc_freq_ = 1;
    int64_t last_qpc_ = 0;
};

} // namespace lucent::win
