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
    Appeal = 3,
    CheckinKeepUsing = 4,
    CheckinClose = 5
};

struct GuardShieldEvent {
    HWND blocked_hwnd = nullptr;
    std::string app_exe;        // Used for unmuting
    std::string program;        // what was judged when that is a terminal: the program in it
    std::string domain;
    std::string url;
    std::string window_title;
    std::string task_id;        // Active task ID (for persisting desktop app whitelists)
    std::string target_label;   // e.g. "Discord" or "X / Twitter"
    GuardPrompt prompt;         // what the card says (prompt.checkin: a usage check-in, not a block)
    std::string service_id;     // check-in: the service and the mark it answers
    int checkin_mark = 0;
    std::string context_cluster;
    std::string cache_target;
    bool allow_once_enabled = false;
    bool appeal_enabled = true;
    bool audio_muted = false;

    GuardTarget target() const { return {program.empty() ? app_exe : program, window_title, domain, url, {}, program.empty() ? std::string() : app_exe}; }
};

// Calm, non-shaming native Direct2D Guard Shield overlay, for blocks and usage check-ins:
//  - Captures the target window's region, downscales 8x, and runs a 4px separable Gaussian blur
//    (~32px effective blur) to frosted-glass out the whole window.
//  - Renders the card (icon, title, message, meter, buttons) above it with the shared overlay spring.
class GuardOverlayWindow final : public LayeredOverlay {
public:
    using ActionCallback = std::function<void(const GuardShieldEvent&, GuardShieldAction)>;

    GuardOverlayWindow() = default;
    ~GuardOverlayWindow() override;

    bool create(HINSTANCE hInstance, ID2D1Factory* d2d_factory, IDWriteFactory* dwrite, ActionCallback on_action);
    void destroy();

    void show_shield(const GuardShieldEvent& ev, bool immediate_anim = false);
    // New text and targets for the window already covered; nothing is captured or focused again.
    void update_shield(const GuardShieldEvent& ev);
    void dismiss(bool immediate = false);
    bool is_visible() const noexcept { return visible_; }
    bool showing_checkin() const noexcept { return visible_ && current_.prompt.checkin; }
    HWND blocked_hwnd() const noexcept { return current_.blocked_hwnd; }
    // Puts the card back in front of the window it covers (keyboard focus included).
    void bring_to_front();

private:
    LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp) override;
    void repaint() override { paint_layered(); }

    struct CardButton {
        std::wstring label;
        float width = 0.0f;
        bool primary = false;
        GuardShieldAction action = GuardShieldAction::ReturnToFocus;
    };

    void capture_and_blur_rect(RECT screen_rc);
    void layout_card();
    float header_h() const noexcept;
    float text_height(IDWriteTextFormat* fmt, const std::wstring& s, float max_w) const;
    void step_animation();
    void paint_layered();
    void render_into(ID2D1RenderTarget* rt, float w_dip, float h_dip, float scale, float offset_y);
    void draw_icon(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, D2D1_RECT_F box);
    void draw_meter(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, D2D1_RECT_F bar);
    void invoke_action(GuardShieldAction act);

    IDWriteFactory* dwrite_ = nullptr;
    ID2D1Factory* d2d_factory_ = nullptr;
    ActionCallback on_action_;

    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_title_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_meta_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_body_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_btn_;
    Microsoft::WRL::ComPtr<ID2D1StrokeStyle> round_stroke_;
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> hourglass_geo_;

    GuardShieldEvent current_{};
    bool visible_ = false;

    // Card layout for current_, measured once per show
    std::vector<CardButton> card_buttons_;
    std::wstring title_w_, meta_w_, message_w_;
    float message_h_ = 20.0f;
    float card_h_ = 176.0f;

    POINT pos_{0, 0};
    float overlay_w_dip_ = 520.0f;
    float overlay_h_dip_ = 280.0f;
    static constexpr float kCardW = 548.0f;
    static constexpr float kPad = 28.0f;
    static constexpr float kIcon = 40.0f;

    // 8x downscaled + 4px Gaussian blurred backdrop (premultiplied BGRA)
    int blur_w_ = 0;
    int blur_h_ = 0;
    std::vector<uint32_t> blur_pixels_;
};
} // namespace lucent::win
