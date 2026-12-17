#pragma once

#include "audio_win.hpp"
#include "lucent/types.hpp"

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace lucent::win {

enum class ReminderAction : int {
    StartAndLaunch = 0,
    Just5Min = 1,
    Reschedule15m = 2
};

// Standalone frameless WS_EX_LAYERED | WS_EX_TOPMOST Direct2D crystal reminder overlay.
// Uses UpdateLayeredWindow + premultiplied ARGB DIB with macOS Crisp spring entrance
// (Scale Pop + Drop) and Dissolve Shrink exit, with accurate DIP-converted mouse hit-testing.
class ReminderOverlayWindow {
public:
    using ActionCallback = std::function<void(const ReminderEvent&, ReminderAction)>;

    ReminderOverlayWindow() = default;
    ~ReminderOverlayWindow();

    bool create(HINSTANCE hInstance, ID2D1Factory* d2d, IDWriteFactory* dwrite, AudioPlayer* audio, ActionCallback on_action);
    void destroy();

    // Presents the undismissable reminder on the active monitor.
    void show_reminder(const ReminderEvent& ev, bool fullscreen_breakthrough, bool immediate_anim = false);
    void hide_reminder(bool immediate = false);
    bool is_visible() const noexcept { return visible_; }
    HWND hwnd() const noexcept { return hwnd_; }
    float dpi_scale() const noexcept { return dpi_ / 96.0f; }

    // Returns current panel rect & button rects in window-DIP coordinates (for QA hit-test & cropping)
    D2D1_RECT_F panel_rect_dip() const noexcept;
    std::vector<D2D1_RECT_F> button_rects_dip() const;

private:
    enum class AnimPhase : int { Idle = 0, In = 1, Out = 2 };

    struct Btn {
        D2D1_RECT_F rect{};
        std::function<void()> click;
    };

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp);
    float compute_panel_height_dip() const noexcept;
    void refresh_dpi_and_metrics();
    void present_now(bool immediate_anim);
    void step_animation();
    void render_layered();
    void draw_btn(int idx, D2D1_RECT_F r, const std::wstring& label, int style, std::function<void()> on_click);
    int hit_test_dip(float x_dip, float y_dip) const noexcept;
    bool animations_enabled() const noexcept;
    void start_watchdog();
    void stop_watchdog();

    HWND hwnd_ = nullptr;
    ID2D1Factory* d2d_ = nullptr;
    IDWriteFactory* dwrite_ = nullptr;
    AudioPlayer* audio_ = nullptr;
    ActionCallback on_action_;

    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> dc_rt_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_h1_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_body_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_small_center_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_mono_;

    ReminderEvent current_{};
    bool visible_ = false;
    bool window_shown_ = false;
    bool pending_fs_breakthrough_ = false;
    uint64_t last_pad_ms_ = 0;

    float dpi_ = 96.0f;
    float panel_h_dip_ = 264.0f;
    int px_w_ = 608;
    int px_h_ = 312;
    POINT pos_{};

    // macOS Crisp spring state (response=0.34s, damping=0.76)
    AnimPhase anim_phase_ = AnimPhase::Idle;
    float anim_p_ = 0.0f;
    float anim_v_ = 0.0f;
    float anim_t_ = 0.0f;
    float anim_opacity_ = 0.0f;
    int64_t qpc_freq_ = 1;
    int64_t last_qpc_ = 0;

    std::vector<Btn> buttons_;
    float mouse_x_dip_ = -1.0f;
    float mouse_y_dip_ = -1.0f;
    int hover_idx_ = -1;
    int pressed_idx_ = -1;
    int focus_idx_ = 1; // Default keyboard focus on primary "Start" action
    bool tracking_mouse_ = false;

    // 10s Crash Dead-Man Watchdog
    std::atomic<bool> watchdog_run_{false};
    std::atomic<uint64_t> last_heartbeat_ms_{0};
    std::thread watchdog_thread_;
};

} // namespace lucent::win
