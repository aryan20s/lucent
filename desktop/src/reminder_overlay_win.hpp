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
    Reschedule15m = 2,
    AfterThis = 3, // start by itself once the running block is over
    StartNow = 4,  // the running block ends, or waits for a habit
};

// What the card shows. A reminder is one of these; the other prompts (time up, pause over, what is next)
// bring their own words and buttons.
struct PromptCard {
    std::string kind;              // empty for a reminder
    std::wstring badge;
    std::wstring meta;             // beside the badge
    std::wstring title;
    std::wstring line;             // detail
    std::wstring line2;            // second detail, in the accent colour
    std::vector<std::wstring> buttons; // the first is the primary one
    bool last_in_corner = false;   // the last one stands at the top right: it takes back what led here
    PadConfig pad{};
    int repeat_sec = 0;            // plays its sound again this often; 0 = once
};

// Standalone frameless topmost Direct2D crystal reminder overlay (spring entrance, fade exit).
class ReminderOverlayWindow final : public LayeredOverlay {
public:
    using ActionCallback = std::function<void(const ReminderEvent&, ReminderAction)>;
    using PromptCallback = std::function<void(const std::string& kind, int button)>;

    ReminderOverlayWindow() = default;
    ~ReminderOverlayWindow() override;

    bool create(HINSTANCE hInstance, ID2D1Factory* d2d, IDWriteFactory* dwrite, AudioPlayer* audio, ActionCallback on_action);
    void destroy();

    // Presents the undismissable reminder on the active monitor. `when` says why it shows and how late it is.
    // `running` is set while a strict block runs: what Start Now does to it, beside waiting for its end.
    void show_reminder(const ReminderEvent& ev, bool fullscreen_breakthrough, bool immediate_anim = false,
                       const std::wstring& when = {}, const std::wstring& running = {});
    // The same card for another prompt; `on_prompt` gets the button pressed.
    void on_prompt(PromptCallback cb) { on_prompt_ = std::move(cb); }
    void show_prompt(PromptCard card, bool fullscreen_breakthrough, bool immediate_anim = false);
    const PromptCard& card() const noexcept { return card_; }
    void press(int button); // as if clicked
    void hide_reminder(bool immediate = false);
    bool is_visible() const noexcept { return visible_ || pending_fs_breakthrough_; } // or about to come over a full-screen game
    const ReminderEvent& current() const noexcept { return current_; } // the one shown last
    // Puts the reminder back above another topmost window.
    void bring_to_front();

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
    void show_card(bool fullscreen_breakthrough, bool immediate_anim);
    void start_watchdog();
    void stop_watchdog();

    IDWriteFactory* dwrite_ = nullptr;
    AudioPlayer* audio_ = nullptr;
    ActionCallback on_action_;
    PromptCallback on_prompt_;

    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_h1_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_body_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_small_center_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_small_;

    ReminderEvent current_{};
    PromptCard card_{};
    std::vector<ReminderAction> actions_; // of a reminder's buttons
    std::atomic<bool> visible_{false}; // also read by the watchdog thread
    std::atomic<bool> stalled_{false}; // the watchdog hid it; it comes back when the app answers again
    bool window_shown_ = false;
    bool pending_fs_breakthrough_ = false;
    bool over_fullscreen_ = false; // a full-screen game may be minimized for it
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
