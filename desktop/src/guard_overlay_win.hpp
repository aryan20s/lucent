#pragma once

#include "lucent/guard_engine.hpp"

#include <d2d1.h>
#include <dwrite.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace lucent::win {

enum class GuardShieldAction : int {
    ReturnToFocus = 0,
    AllowOnce = 1,
    EmergencyExit = 2,
    Appeal = 3
};

struct GuardShieldEvent {
    HWND blocked_hwnd = nullptr;
    std::string app_exe;        // Used for unmuting & desktop app task whitelisting
    std::string domain;
    std::string url;
    std::string window_title;
    std::string task_id;        // Active task ID (for persisting desktop app whitelists)
    std::string target_label;   // e.g. "Discord" or "X / Twitter"
    std::string badge_label;    // e.g. "Blocked", "Daily Limit", or "Focused"
    std::string reason;         // e.g. "X / Twitter is blocked (0 min limit)"
    std::string context_cluster;
    std::string cache_target;
    bool allow_once_enabled = false;
    bool appeal_enabled = true;
    bool audio_muted = false;
};

// Calm, non-shaming native Direct2D Guard Shield overlay:
//  - Captures the blocked app's window region, downscales 8x, and runs a 4px separable Gaussian blur
//    (~32px effective blur) to frosted-glass out the entire blocked application window.
//  - Renders the crisp Guard Shield dialog above the blurred overlay with macOS Crisp spring physics.
class GuardOverlayWindow {
public:
    using ActionCallback = std::function<void(const GuardShieldEvent&, GuardShieldAction)>;

    GuardOverlayWindow() = default;
    ~GuardOverlayWindow();

    bool create(HINSTANCE hInstance, ID2D1Factory* d2d_factory, IDWriteFactory* dwrite, ActionCallback on_action);
    void destroy();

    void show_shield(const GuardShieldEvent& ev, bool immediate_anim = false);
    void dismiss(bool immediate = false);
    bool is_visible() const noexcept { return visible_; }
    HWND hwnd() const noexcept { return hwnd_; }
    HWND blocked_hwnd() const noexcept { return current_.blocked_hwnd; }

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp);

    void capture_and_blur_rect(RECT screen_rc);
    void start_anim_timer();
    void stop_anim_timer();
    void step_animation();
    void paint_layered();
    void render_into(ID2D1RenderTarget* rt, float w_dip, float h_dip, float scale, float offset_y, float alpha);
    void invoke_action(GuardShieldAction act);
    int hit_test_button(float x_dip, float y_dip) const noexcept;
    static bool pt_in_rect(float x, float y, D2D1_RECT_F r) noexcept;

    enum class AnimState { Hidden, Entering, Idle, Exiting };

    HWND hwnd_ = nullptr;
    ID2D1Factory* d2d_factory_ = nullptr;
    IDWriteFactory* dwrite_ = nullptr;
    ActionCallback on_action_;

    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_badge_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_title_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_body_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_btn_;

    GuardShieldEvent current_{};
    bool visible_ = false;
    int hovered_btn_ = -1;
    int pressed_btn_ = -1;
    int focused_btn_ = 0;
    bool tracking_mouse_ = false;

    float dpi_ = 96.0f;
    float overlay_w_dip_ = 520.0f;
    float overlay_h_dip_ = 280.0f;
    static constexpr float kCardW = 468.0f;
    static constexpr float kCardH = 224.0f;

    // 8x downscaled + 4px Gaussian blurred backdrop (premultiplied BGRA)
    int blur_w_ = 0;
    int blur_h_ = 0;
    std::vector<uint32_t> blur_pixels_;

    D2D1_RECT_F btn_rects_[3]{};
    bool btn_visible_[3]{true, false, true};

    AnimState anim_state_ = AnimState::Hidden;
    float spring_pos_ = 0.0f;
    float spring_vel_ = 0.0f;
    float anim_elapsed_ = 0.0f;
    int64_t qpc_freq_ = 1;
    int64_t last_qpc_ = 0;
    bool anim_timer_on_ = false;
};

} // namespace lucent::win
