#pragma once

#include "layered_overlay_win.hpp"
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
//  - Renders the crisp Guard Shield dialog above the blurred overlay with the shared overlay spring.
class GuardOverlayWindow final : public LayeredOverlay {
public:
    using ActionCallback = std::function<void(const GuardShieldEvent&, GuardShieldAction)>;

    GuardOverlayWindow() = default;
    ~GuardOverlayWindow() override;

    bool create(HINSTANCE hInstance, ID2D1Factory* d2d_factory, IDWriteFactory* dwrite, ActionCallback on_action);
    void destroy();

    void show_shield(const GuardShieldEvent& ev, bool immediate_anim = false);
    void dismiss(bool immediate = false);
    bool is_visible() const noexcept { return visible_; }
    HWND blocked_hwnd() const noexcept { return current_.blocked_hwnd; }

private:
    LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp) override;
    void repaint() override { paint_layered(); }

    void capture_and_blur_rect(RECT screen_rc);
    void step_animation();
    void paint_layered();
    void render_into(ID2D1RenderTarget* rt, float w_dip, float h_dip, float scale, float offset_y);
    void invoke_action(GuardShieldAction act);

    IDWriteFactory* dwrite_ = nullptr;
    ActionCallback on_action_;

    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_badge_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_title_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_body_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_btn_;

    GuardShieldEvent current_{};
    bool visible_ = false;

    POINT pos_{0, 0};
    float overlay_w_dip_ = 520.0f;
    float overlay_h_dip_ = 280.0f;
    static constexpr float kCardW = 468.0f;
    static constexpr float kCardH = 224.0f;

    // 8x downscaled + 4px Gaussian blurred backdrop (premultiplied BGRA)
    int blur_w_ = 0;
    int blur_h_ = 0;
    std::vector<uint32_t> blur_pixels_;
};
} // namespace lucent::win
