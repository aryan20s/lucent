#pragma once

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace lucent::win {

// Honors "Show animations in Windows" (SPI_GETCLIENTAREAANIMATION).
bool system_animations_enabled() noexcept;

// The one entrance/exit motion every overlay uses: a critically-tuned spring for the entrance
// (substepped, so it behaves the same at any timer rate) with a short fade, and a timed exit.
class OverlayAnimator {
public:
    enum class Phase { Idle, In, Out };
    enum class Step { Running, Shown, Hidden };

    static constexpr float kResponse = 0.34f; // seconds per natural period
    static constexpr float kDamping  = 0.76f;
    static constexpr float kFadeIn   = 0.14f;
    static constexpr float kExit     = 0.18f;

    void begin_in() noexcept;
    void begin_out() noexcept;
    void snap_shown() noexcept;
    void snap_hidden() noexcept;
    // Advances by wall-clock time since the previous call. Shown/Hidden: the phase just finished.
    Step step() noexcept;

    Phase phase() const noexcept { return phase_; }
    float spring() const noexcept { return p_; }               // 0 -> 1 (may overshoot) while entering
    float exit_progress() const noexcept;                      // 0 -> 1 while exiting
    float opacity() const noexcept { return opacity_; }

private:
    void mark_time() noexcept;

    Phase phase_ = Phase::Idle;
    float p_ = 0.0f;
    float v_ = 0.0f;
    float t_ = 0.0f;
    float opacity_ = 0.0f;
    int64_t last_qpc_ = 0;
};

// Buttons an overlay registers while drawing, plus hover / press / keyboard-focus state.
class OverlayButtons {
public:
    void clear() noexcept { items_.clear(); }
    void add(D2D1_RECT_F r, std::function<void()> on_click) { items_.push_back({r, std::move(on_click)}); }
    void reset(int focus) noexcept { hover_ = -1; pressed_ = -1; focus_ = focus; }

    size_t size() const noexcept { return items_.size(); }
    int count() const noexcept { return static_cast<int>(items_.size()); }
    std::vector<D2D1_RECT_F> rects() const;

    bool hovered(int i) const noexcept { return hover_ == i; }
    bool pressed(int i) const noexcept { return pressed_ == i && hover_ == i; }
    bool focused(int i) const noexcept { return focus_ == i; }

    int hit(float x_dip, float y_dip) const noexcept;
    bool set_hover(int idx) noexcept;           // true if changed
    void press(int idx) noexcept { pressed_ = idx; hover_ = idx; }
    void clear_hover() noexcept { hover_ = -1; }
    // Clicks the button under the pointer if it is the one that was pressed. True if clicked.
    bool release(int idx);
    void cycle_focus(bool backwards) noexcept;
    bool activate_focused();

private:
    struct Item {
        D2D1_RECT_F rect{};
        std::function<void()> click;
    };
    bool invoke(int idx);

    std::vector<Item> items_;
    int hover_ = -1;
    int pressed_ = -1;
    int focus_ = 0;
};

// Shared plumbing for Lucent's topmost WS_EX_LAYERED Direct2D overlays: window class + WndProc
// thunk, per-monitor DPI, a DC render target presented through UpdateLayeredWindow, the
// entrance/exit animator and its timer, and pointer / keyboard routing into OverlayButtons.
class LayeredOverlay {
public:
    LayeredOverlay() = default;
    LayeredOverlay(const LayeredOverlay&) = delete;
    LayeredOverlay& operator=(const LayeredOverlay&) = delete;
    virtual ~LayeredOverlay() = default;

    HWND hwnd() const noexcept { return hwnd_; }
    float dpi_scale() const noexcept { return dpi_ / 96.0f; }

    // Visual QA: while enabled, present() keeps a copy of the last frame so it can be saved
    // without reading the screen (which is black on a locked or remote session).
    void set_frame_capture(bool on) { capture_frames_ = on; if (!on) { last_frame_.clear(); last_w_ = last_h_ = 0; } }
    // Saves the crop (window pixels) of the last presented frame as a BMP, over black.
    bool save_last_frame_bmp(const std::wstring& path, RECT crop_px) const;
    int last_frame_width() const noexcept { return last_w_; }
    int last_frame_height() const noexcept { return last_h_; }

protected:
    bool create_window(HINSTANCE hInstance, const wchar_t* class_name, const wchar_t* title,
                       DWORD ex_style, int w_px, int h_px);
    bool create_render_target(ID2D1Factory* d2d, D2D1_RENDER_TARGET_TYPE type = D2D1_RENDER_TARGET_TYPE_DEFAULT);
    void destroy_window();

    // Re-reads the window's DPI (never below 96).
    void refresh_dpi();
    float px_to_dip(int px) const noexcept { return static_cast<float>(px) * 96.0f / dpi_; }

    // True when a normal window covers this topmost one: "Show desktop" and some full-screen apps leave it behind.
    bool behind_normal_window() const noexcept;
    // Puts it back above every window, other topmost ones included, without taking the keyboard.
    void raise() noexcept;

    // Renders `draw` into a premultiplied w_px x h_px surface and shows it at `pos` with `opacity`.
    void present(POINT pos, int w_px, int h_px, float opacity, const std::function<void(ID2D1RenderTarget*)>& draw);

    void start_anim_timer();
    void stop_anim_timer();
    bool is_anim_timer(WPARAM timer_id) const noexcept { return timer_id == kAnimTimerId; }

    // Mouse messages for buttons_. `interactive` false: only releases capture / tracking state.
    // Returns true for the messages it owns (WM_MOUSEMOVE, WM_MOUSELEAVE, WM_LBUTTONDOWN, WM_LBUTTONUP).
    bool route_pointer(UINT msg, LPARAM lp, bool interactive);
    // Tab / Shift+Tab / Left / Right move focus; Enter / Space click it. Returns true if handled.
    bool route_button_key(WPARAM vk);

    virtual LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp) = 0;
    virtual void repaint() = 0;

    HWND hwnd_ = nullptr;
    float dpi_ = 96.0f;
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> dc_rt_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    OverlayAnimator anim_;
    OverlayButtons buttons_;

private:
    static constexpr UINT_PTR kAnimTimerId = 0x4C41; // per-window, so one id serves every overlay
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    bool anim_timer_on_ = false;
    bool tracking_mouse_ = false;
    bool capture_frames_ = false;
    std::vector<uint8_t> last_frame_;
    int last_w_ = 0;
    int last_h_ = 0;
};

// Creates a Segoe UI text format with vertical centering and optional single-line ellipsis trimming.
// Text in the cards that open over other apps, placed by its capitals like AppWindow::draw_cap; returns its baseline.
float overlay_cap(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const std::wstring& s, float l, float y, float r,
                  IDWriteTextFormat* fmt, D2D1_COLOR_F col);
float overlay_text_w(IDWriteFactory* dwrite, IDWriteTextFormat* fmt, const std::wstring& s);

Microsoft::WRL::ComPtr<IDWriteTextFormat> make_overlay_text_format(
    IDWriteFactory* dwrite, float size, DWRITE_FONT_WEIGHT weight,
    DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING, bool single_line = true);

} // namespace lucent::win
