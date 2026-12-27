#include "reminder_overlay_win.hpp"
#include "platform_win.hpp"
#include "theme.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace lucent::win {

using namespace lucent::ui::theme;
using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT_PTR kTimerTopmostId        = 101;
constexpr UINT_PTR kTimerFsBreakthroughId = 102;

constexpr float kOverlayDipW = 544.0f;
constexpr float kCanvasPad   = 24.0f; // Transparent margin for unclipped spring overshoot + drop

const wchar_t* strictness_badge_text(Strictness s) noexcept {
    switch (s) {
    case Strictness::L1_Gentle:   return L"Gentle";
    case Strictness::L2_Focused:  return L"Focused";
    case Strictness::L3_Lockdown: return L"Lockdown";
    case Strictness::Rest:        return L"Rest";
    }
    return L"Focused";
}

// Vertical two- or three-stop gradient fill / stroke helpers
ComPtr<ID2D1LinearGradientBrush> vertical_gradient(ID2D1RenderTarget* rt, const D2D1_GRADIENT_STOP* stops, UINT32 n,
                                                   float y0, float y1) {
    ComPtr<ID2D1GradientStopCollection> coll;
    ComPtr<ID2D1LinearGradientBrush> grad;
    if (SUCCEEDED(rt->CreateGradientStopCollection(stops, n, coll.GetAddressOf()))) {
        rt->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, y0), D2D1::Point2F(0, y1)),
            coll.Get(), grad.GetAddressOf());
    }
    return grad;
}

} // namespace

ReminderOverlayWindow::~ReminderOverlayWindow() {
    destroy();
}

float ReminderOverlayWindow::compute_panel_height_dip() const noexcept {
    // Title ends at 86; details well (if any) at 96; actions 20 below the content, 38 tall, 20 above the edge
    const bool has_step = !card_.line.empty();
    const bool has_link = !card_.line2.empty();
    const float content_bottom = (has_step && has_link) ? (96.0f + 70.0f)
                               : (has_step || has_link) ? (96.0f + 40.0f)
                                                        : 90.0f;
    return content_bottom + 20.0f + 38.0f + 20.0f;
}

D2D1_RECT_F ReminderOverlayWindow::panel_rect_dip() const noexcept {
    return D2D1::RectF(kCanvasPad, kCanvasPad, kCanvasPad + kOverlayDipW, kCanvasPad + panel_h_dip_);
}

bool ReminderOverlayWindow::create(
    HINSTANCE hInstance, ID2D1Factory* d2d, IDWriteFactory* dwrite, AudioPlayer* audio, ActionCallback on_action) {
    dwrite_ = dwrite;
    audio_ = audio;
    on_action_ = std::move(on_action);

    fmt_h1_ = make_overlay_text_format(dwrite_, 21.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    fmt_body_ = make_overlay_text_format(dwrite_, 13.5f, DWRITE_FONT_WEIGHT_NORMAL);
    fmt_small_center_ = make_overlay_text_format(dwrite_, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
    fmt_mono_ = make_overlay_text_format(dwrite_, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    if (!fmt_h1_ || !fmt_body_ || !fmt_small_center_ || !fmt_mono_) return false;

    if (!create_window(hInstance, L"LucentUndismissableReminder", L"Reminder",
                       WS_EX_TOPMOST | WS_EX_TOOLWINDOW, px_w_, px_h_)) {
        return false;
    }
    refresh_dpi_and_metrics();
    if (!create_render_target(d2d)) return false;

    start_watchdog();
    return true;
}

void ReminderOverlayWindow::destroy() {
    stop_watchdog();
    if (hwnd_) {
        KillTimer(hwnd_, kTimerTopmostId);
        KillTimer(hwnd_, kTimerFsBreakthroughId);
    }
    destroy_window();
    visible_ = false;
    window_shown_ = false;
}

void ReminderOverlayWindow::refresh_dpi_and_metrics() {
    if (!hwnd_) return;
    refresh_dpi();
    panel_h_dip_ = compute_panel_height_dip();
    const float scale = dpi_scale();
    px_w_ = static_cast<int>(std::round((kOverlayDipW + kCanvasPad * 2.0f) * scale));
    px_h_ = static_cast<int>(std::round((panel_h_dip_ + kCanvasPad * 2.0f) * scale));
}

void ReminderOverlayWindow::start_watchdog() {
    watchdog_run_.store(true);
    last_heartbeat_ms_.store(GetTickCount64());
    watchdog_thread_ = std::thread([this]() {
        while (watchdog_run_.load()) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            if (!watchdog_run_.load()) break;
            if (visible_ && hwnd_) {
                const uint64_t now = GetTickCount64();
                const uint64_t hb = last_heartbeat_ms_.load();
                if (now > hb && (now - hb) > 10000ULL) {
                    // Dead-man safety switch: release topmost if UI thread stalled >10s
                    SetWindowPos(hwnd_, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                    ShowWindowAsync(hwnd_, SW_HIDE);
                    visible_ = false;
                }
            }
        }
    });
}

void ReminderOverlayWindow::stop_watchdog() {
    watchdog_run_.store(false);
    if (watchdog_thread_.joinable()) {
        watchdog_thread_.join();
    }
}

void ReminderOverlayWindow::show_reminder(const ReminderEvent& ev, bool fullscreen_breakthrough, bool immediate_anim) {
    if (!hwnd_) return;
    current_ = ev;
    card_ = PromptCard{};
    card_.badge = strictness_badge_text(ev.strictness);
    card_.meta = PlatformWin::to_wide(ev.trigger_reason);
    card_.title = PlatformWin::to_wide(ev.title);
    if (!ev.tiny_action.empty()) card_.line = L"First 5 min: " + PlatformWin::to_wide(ev.tiny_action);
    if (!ev.launch_target.empty()) card_.line2 = L"Opens: " + PlatformWin::to_wide(ev.launch_target);
    card_.buttons = {ev.launch_target.empty() ? L"Start Block" : L"Start & Open", L"Start 5 min", L"Delay 15 min"};
    card_.pad = ev.pad;
    card_.repeat_sec = 8;
    show_card(fullscreen_breakthrough, immediate_anim);
}

void ReminderOverlayWindow::show_prompt(PromptCard card, bool fullscreen_breakthrough, bool immediate_anim) {
    if (!hwnd_) return;
    current_ = ReminderEvent{};
    card_ = std::move(card);
    show_card(fullscreen_breakthrough, immediate_anim);
}

void ReminderOverlayWindow::show_card(bool fullscreen_breakthrough, bool immediate_anim) {
    buttons_.reset(/*focus=*/1); // keyboard focus starts on the primary action, after Play Sound
    last_heartbeat_ms_.store(GetTickCount64());

    if (audio_) {
        audio_->play_async(card_.pad);
        last_pad_ms_ = GetTickCount64();
    }

    // Safe Exclusive Fullscreen Breakthrough: 5-second warm-pad heads-up -> clean minimize -> topmost overlay
    if (fullscreen_breakthrough && PlatformWin::is_exclusive_fullscreen()) {
        pending_fs_breakthrough_ = true;
        SetTimer(hwnd_, kTimerFsBreakthroughId, 5000, nullptr);
        return;
    }

    present_now(immediate_anim);
}

void ReminderOverlayWindow::present_now(bool immediate_anim) {
    if (!hwnd_) return;
    pending_fs_breakthrough_ = false;
    KillTimer(hwnd_, kTimerFsBreakthroughId);

    refresh_dpi_and_metrics();

    const RECT mon = PlatformWin::active_monitor_rect(/*work_area=*/false);
    pos_.x = mon.left + ((mon.right - mon.left) - px_w_) / 2;
    pos_.y = mon.top + ((mon.bottom - mon.top) - px_h_) / 2;

    visible_ = true;
    last_heartbeat_ms_.store(GetTickCount64());

    const bool animate = !immediate_anim && system_animations_enabled();
    if (animate) {
        anim_.begin_in();
    } else {
        stop_anim_timer();
        anim_.snap_shown();
    }

    render_layered();
    SetWindowPos(hwnd_, HWND_TOPMOST, pos_.x, pos_.y, px_w_, px_h_, SWP_SHOWWINDOW);
    ShowWindow(hwnd_, SW_SHOWNORMAL);
    window_shown_ = true;
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);
    SetTimer(hwnd_, kTimerTopmostId, 500, nullptr);
    if (animate) start_anim_timer();
}

void ReminderOverlayWindow::hide_reminder(bool immediate) {
    if (!hwnd_) return;
    visible_ = false;
    pending_fs_breakthrough_ = false;
    buttons_.reset(/*focus=*/1);
    if (GetCapture() == hwnd_) ReleaseCapture();
    KillTimer(hwnd_, kTimerTopmostId);
    KillTimer(hwnd_, kTimerFsBreakthroughId);

    if (!window_shown_) {
        stop_anim_timer();
        anim_.snap_hidden();
        return;
    }

    if (immediate || !system_animations_enabled()) {
        stop_anim_timer();
        anim_.snap_hidden();
        ShowWindow(hwnd_, SW_HIDE);
        window_shown_ = false;
        return;
    }

    anim_.begin_out();
    start_anim_timer();
}

void ReminderOverlayWindow::bring_to_front() {
    if (!visible_ || !hwnd_) return;
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);
}

void ReminderOverlayWindow::step_animation() {
    const OverlayAnimator::Phase phase = anim_.phase();
    if (phase == OverlayAnimator::Phase::Idle) {
        stop_anim_timer();
        return;
    }
    const OverlayAnimator::Step st = anim_.step();
    if (st == OverlayAnimator::Step::Hidden) {
        stop_anim_timer();
        ShowWindow(hwnd_, SW_HIDE);
        window_shown_ = false;
        return;
    }
    if (st == OverlayAnimator::Step::Shown) stop_anim_timer();
    render_layered();
}

void ReminderOverlayWindow::press(int button) {
    if (!visible_ || button < 0 || button >= static_cast<int>(card_.buttons.size())) return;
    const ReminderEvent ev = current_;
    const std::string kind = card_.kind;
    hide_reminder();
    if (!kind.empty()) {
        if (on_prompt_) on_prompt_(kind, button);
    } else if (on_action_) {
        on_action_(ev, static_cast<ReminderAction>(button));
    }
}

LRESULT ReminderOverlayWindow::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SYSCOMMAND:
        // Block Alt+F4 / system close so the reminder cannot be silently dismissed
        if ((wp & 0xFFF0) == SC_CLOSE) return 0;
        return DefWindowProcW(hwnd_, msg, wp, lp);
    case WM_CLOSE:
        return 0;
    case WM_DPICHANGED:
        refresh_dpi_and_metrics();
        if (window_shown_) render_layered();
        return 0;
    case WM_KEYDOWN:
        if (!visible_) return 0;
        if (!route_button_key(wp) && (wp == VK_RETURN || wp == VK_SPACE)) {
            press(0);
        }
        return 0;
    case WM_TIMER:
        if (is_anim_timer(wp)) {
            step_animation();
        } else if (wp == kTimerFsBreakthroughId && pending_fs_breakthrough_) {
            PlatformWin::breakthrough_exclusive_fullscreen();
            present_now(false);
        } else if (wp == kTimerTopmostId && visible_) {
            last_heartbeat_ms_.store(GetTickCount64());
            SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            const uint64_t now = GetTickCount64();
            if (audio_ && card_.repeat_sec > 0 && now - last_pad_ms_ >= static_cast<uint64_t>(card_.repeat_sec) * 1000ULL + 500ULL) {
                audio_->play_async(card_.pad);
                last_pad_ms_ = now;
            }
        }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            return TRUE;
        }
        return DefWindowProcW(hwnd_, msg, wp, lp);
    case WM_MOUSEMOVE:
    case WM_MOUSELEAVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
        route_pointer(msg, lp, visible_);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    default:
        return DefWindowProcW(hwnd_, msg, wp, lp);
    }
}

void ReminderOverlayWindow::draw_btn(D2D1_RECT_F r, const std::wstring& label, bool primary, std::function<void()> on_click) {
    const int idx = buttons_.count();
    const bool hov = buttons_.hovered(idx);
    const bool down = buttons_.pressed(idx);
    const bool foc = buttons_.focused(idx);

    D2D1_COLOR_F top = hov ? rgba(214, 238, 255, 0.22f) : kGlassBtnTop;
    D2D1_COLOR_F bot = hov ? rgba(130, 184, 242, 0.14f) : kGlassBtnBottom;
    D2D1_COLOR_F rim = foc ? kFocusRing : (hov ? rgba(210, 238, 255, 0.56f) : kGlassBtnBorder);
    if (primary) {
        top = down ? rgba(48, 128, 224, 0.85f) : (hov ? rgba(108, 192, 255, 0.84f) : kJewelTop);
        bot = kJewelBottom;
        rim = foc ? kFocusRing : (hov ? rgba(190, 228, 255, 0.72f) : kJewelRim);
    }

    const D2D1_GRADIENT_STOP stops[2] = {{0.0f, top}, {1.0f, bot}};
    if (auto grad = vertical_gradient(dc_rt_.Get(), stops, 2, r.top, r.bottom)) {
        dc_rt_->FillRoundedRectangle(D2D1::RoundedRect(r, kCornerRadius, kCornerRadius), grad.Get());
    }
    const float sw = foc ? 1.5f : 1.0f;
    brush_->SetColor(rim);
    dc_rt_->DrawRoundedRectangle(inset_rrect(r, kCornerRadius, sw), brush_.Get(), sw);
    brush_->SetColor(kTextPrimary);
    dc_rt_->DrawTextW(label.c_str(), static_cast<UINT32>(label.size()), fmt_small_center_.Get(), r, brush_.Get());
    buttons_.add(r, std::move(on_click));
}

void ReminderOverlayWindow::render_layered() {
    present(pos_, px_w_, px_h_, anim_.opacity(), [this](ID2D1RenderTarget* rt) { draw_panel(rt); });
}

void ReminderOverlayWindow::draw_panel(ID2D1RenderTarget* rt) {
    const D2D1_RECT_F pr = panel_rect_dip();
    const float rad = 16.0f;
    const D2D1_ROUNDED_RECT outer = D2D1::RoundedRect(pr, rad, rad);

    // Scale Pop + Drop (entrance) / Dissolve Shrink (exit), center origin
    float ty = 0.0f, sc = 1.0f;
    if (anim_.phase() == OverlayAnimator::Phase::In) {
        sc = 0.84f + 0.16f * anim_.spring();
        ty = -14.0f * (1.0f - anim_.spring());
    } else if (anim_.phase() == OverlayAnimator::Phase::Out) {
        const float u = anim_.exit_progress();
        sc = 1.0f - 0.14f * (u * u * (2.2f - 1.2f * u));
    }
    const D2D1_POINT_2F center = D2D1::Point2F((pr.left + pr.right) * 0.5f, (pr.top + pr.bottom) * 0.5f);
    rt->SetTransform(D2D1::Matrix3x2F::Scale(sc, sc, center) * D2D1::Matrix3x2F::Translation(0.0f, ty));

    // Frosted dark sapphire crystal panel
    {
        const D2D1_GRADIENT_STOP stops[2] = {{0.0f, rgba(22, 44, 78, 0.97f)}, {1.0f, rgba(9, 18, 36, 0.98f)}};
        if (auto bg = vertical_gradient(rt, stops, 2, pr.top, pr.bottom)) rt->FillRoundedRectangle(outer, bg.Get());
    }
    // Smooth top-lit glass rim
    {
        const D2D1_GRADIENT_STOP stops[3] = {
            {0.00f, rgba(224, 244, 255, 0.44f)},
            {0.52f, rgba(196, 230, 255, 0.30f)},
            {1.00f, rgba(182, 224, 255, 0.24f)}
        };
        if (auto rim = vertical_gradient(rt, stops, 3, pr.top, pr.top + 24.0f)) {
            rt->DrawRoundedRectangle(inset_rrect(pr, rad, 1.25f), rim.Get(), 1.25f);
        } else {
            brush_->SetColor(rgba(182, 224, 255, 0.34f));
            rt->DrawRoundedRectangle(inset_rrect(pr, rad, 1.25f), brush_.Get(), 1.25f);
        }
    }

    const float l = pr.left + 22.0f;
    const float r = pr.right - 22.0f;

    // Clean header: Strictness badge + plain timing context
    const std::wstring& badge = card_.badge;
    const float badge_w = std::max(68.0f, static_cast<float>(badge.size()) * 7.0f + 22.0f);
    const D2D1_RECT_F badge_rc = D2D1::RectF(l, pr.top + 20.0f, l + badge_w, pr.top + 42.0f);
    brush_->SetColor(rgba(84, 174, 255, 0.20f));
    rt->FillRoundedRectangle(D2D1::RoundedRect(badge_rc, 11.0f, 11.0f), brush_.Get());
    brush_->SetColor(kAccentCyan);
    rt->DrawTextW(badge.c_str(), static_cast<UINT32>(badge.size()), fmt_small_center_.Get(), badge_rc, brush_.Get());

    if (!card_.meta.empty()) {
        const std::wstring& timing = card_.meta;
        brush_->SetColor(kTextSecondary);
        rt->DrawTextW(timing.c_str(), static_cast<UINT32>(timing.size()), fmt_mono_.Get(),
                      D2D1::RectF(badge_rc.right + 10.0f, pr.top + 20.0f, r - 104.0f, pr.top + 42.0f), brush_.Get());
    }

    draw_btn(D2D1::RectF(r - 96.0f, pr.top + 18.0f, r, pr.top + 44.0f), L"Play Sound", false, [this]() {
        if (audio_) {
            audio_->play_async(card_.pad);
            last_pad_ms_ = GetTickCount64();
        }
    });

    // Task Title
    const std::wstring& title = card_.title;
    brush_->SetColor(kTextPrimary);
    rt->DrawTextW(title.c_str(), static_cast<UINT32>(title.size()), fmt_h1_.Get(),
                  D2D1::RectF(l, pr.top + 54.0f, r, pr.top + 86.0f), brush_.Get());

    // Details well: only render rows that actually have content
    const bool has_step = !card_.line.empty();
    const bool has_link = !card_.line2.empty();
    if (has_step || has_link) {
        const float well_h = (has_step && has_link) ? 70.0f : 40.0f;
        const D2D1_RECT_F well = D2D1::RectF(l, pr.top + 96.0f, r, pr.top + 96.0f + well_h);
        brush_->SetColor(kWellBg);
        rt->FillRoundedRectangle(D2D1::RoundedRect(well, kCornerRadius, kCornerRadius), brush_.Get());
        brush_->SetColor(kWellBorder);
        rt->DrawRoundedRectangle(inset_rrect(well, kCornerRadius, 1.0f), brush_.Get(), 1.0f);

        float wy = well.top + 8.0f;
        if (has_step) {
            const std::wstring& step_line = card_.line;
            brush_->SetColor(kTextSecondary);
            rt->DrawTextW(step_line.c_str(), static_cast<UINT32>(step_line.size()), fmt_body_.Get(),
                          D2D1::RectF(well.left + 14.0f, wy, well.right - 14.0f, wy + 24.0f), brush_.Get());
            wy += 30.0f; // 8 above, 6 between, 8 below
        }
        if (has_link) {
            const std::wstring& target_line = card_.line2;
            brush_->SetColor(kAccentCyan);
            rt->DrawTextW(target_line.c_str(), static_cast<UINT32>(target_line.size()), fmt_mono_.Get(),
                          D2D1::RectF(well.left + 14.0f, wy, well.right - 14.0f, wy + 24.0f), brush_.Get());
        }
    }

    // Equal-width action buttons across [l..r]
    const float by = pr.bottom - 58.0f;
    const float bh = 38.0f;
    const float gap = card_.buttons.size() > 3 ? 8.0f : kLargeSpacing;
    const float n = static_cast<float>(card_.buttons.size());
    const float bw = std::floor((r - l - gap * (n - 1.0f)) / std::max(1.0f, n));
    float x = l;
    for (size_t i = 0; i < card_.buttons.size(); ++i) {
        const float right = i + 1 == card_.buttons.size() ? r : x + bw;
        draw_btn(D2D1::RectF(x, by, right, by + bh), card_.buttons[i], i == 0, [this, i]() { press(static_cast<int>(i)); });
        x += bw + gap;
    }
}

} // namespace lucent::win
