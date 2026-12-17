#pragma once

#include "audio_win.hpp"
#include "layered_overlay_win.hpp"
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

// Standalone frameless topmost Direct2D crystal reminder overlay (spring entrance, fade exit).
class ReminderOverlayWindow final : public LayeredOverlay {
public:
    using ActionCallback = std::function<void(const ReminderEvent&, ReminderAction)>;

    ReminderOverlayWindow() = default;
    ~ReminderOverlayWindow() override;

    bool create(HINSTANCE hInstance, ID2D1Factory* d2d, IDWriteFactory* dwrite, AudioPlayer* audio, ActionCallback on_action);
    void destroy();

    // Presents the undismissable reminder on the active monitor.
    void show_reminder(const ReminderEvent& ev, bool fullscreen_breakthrough, bool immediate_anim = false);
    void hide_reminder(bool immediate = false);
    bool is_visible() const noexcept { return visible_; }

    // Returns current panel rect & button rects in window-DIP coordinates (for QA hit-test & cropping)
    D2D1_RECT_F panel_rect_dip() const noexcept;
    std::vector<D2D1_RECT_F> button_rects_dip() const { return buttons_.rects(); }

private:
    LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp) override;
    void repaint() override { render_layered(); }

    float compute_panel_height_dip() const noexcept;
    void refresh_dpi_and_metrics();
    void present_now(bool immediate_anim);
    void step_animation();
    void render_layered();
    void draw_panel(ID2D1RenderTarget* rt);
    void draw_btn(D2D1_RECT_F r, const std::wstring& label, bool primary, std::function<void()> on_click);
    void act(ReminderAction action);
    void start_watchdog();
    void stop_watchdog();

    IDWriteFactory* dwrite_ = nullptr;
    AudioPlayer* audio_ = nullptr;
    ActionCallback on_action_;

    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_h1_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_body_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_small_center_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_mono_;

    ReminderEvent current_{};
    std::atomic<bool> visible_{false}; // also read by the watchdog thread
    bool window_shown_ = false;
    bool pending_fs_breakthrough_ = false;
    uint64_t last_pad_ms_ = 0;

    float panel_h_dip_ = 266.0f;
    int px_w_ = 608;
    int px_h_ = 312;
    POINT pos_{};

    // 10s Crash Dead-Man Watchdog
    std::atomic<bool> watchdog_run_{false};
    std::atomic<uint64_t> last_heartbeat_ms_{0};
    std::thread watchdog_thread_;
};
} // namespace lucent::win
