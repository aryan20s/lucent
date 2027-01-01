#include "reminder_overlay_win.hpp"
#include "platform_win.hpp"
#include "theme.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

namespace lucent::win {

using namespace lucent::ui::theme;
using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT_PTR kTimerTopmostId        = 101;
constexpr UINT_PTR kTimerFsBreakthroughId = 102;

constexpr float kOverlayDipW = 548.0f;
constexpr float kPad         = 28.0f;
constexpr float kUnderTitle  = 20.0f;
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

} // namespace

ReminderOverlayWindow::~ReminderOverlayWindow() {
    destroy();
}

float ReminderOverlayWindow::compute_panel_height_dip() const noexcept {
    const bool one = !card_.line.empty() || !card_.line2.empty(), two = !card_.line.empty() && !card_.line2.empty();
    return kPad + kPillH + kGapPart + kCap24 + (one ? kUnderTitle + kCap15 : 0.0f) + (two ? kGapItem + kCap13 : 0.0f) + kGapCard + kButtonH + kPad;
}

D2D1_RECT_F ReminderOverlayWindow::panel_rect_dip() const noexcept {
    return D2D1::RectF(kCanvasPad, kCanvasPad, kCanvasPad + kOverlayDipW, kCanvasPad + panel_h_dip_);
}

bool ReminderOverlayWindow::create(
    HINSTANCE hInstance, ID2D1Factory* d2d, IDWriteFactory* dwrite, AudioPlayer* audio, ActionCallback on_action) {
    dwrite_ = dwrite;
    audio_ = audio;
    on_action_ = std::move(on_action);

    fmt_h1_ = make_overlay_text_format(dwrite_, 24.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    fmt_body_ = make_overlay_text_format(dwrite_, 15.0f, DWRITE_FONT_WEIGHT_NORMAL);
    fmt_small_ = make_overlay_text_format(dwrite_, 13.0f, DWRITE_FONT_WEIGHT_NORMAL);
    fmt_small_center_ = make_overlay_text_format(dwrite_, 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
    if (!fmt_h1_ || !fmt_body_ || !fmt_small_ || !fmt_small_center_) return false;

    if (!create_window(hInstance, L"LucentUndismissableReminder", L"Reminder",
                       WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, px_w_, px_h_)) {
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
        uint64_t looked = GetTickCount64();
        while (watchdog_run_.load()) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            if (!watchdog_run_.load()) break;
            const uint64_t before = std::exchange(looked, GetTickCount64());
            if (looked - before > 5000ULL) { // the computer slept, and the card's own timer with it
                last_heartbeat_ms_.store(looked);
                continue;
            }
            if (visible_ && hwnd_) {
                const uint64_t now = looked;
                const uint64_t hb = last_heartbeat_ms_.load();
                if (now > hb && (now - hb) > 10000ULL) {
                    // Dead-man safety switch: out of the way while the UI thread is stalled for >10s
                    if (!stalled_.exchange(true)) {
                        SetWindowPos(hwnd_, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
                        ShowWindowAsync(hwnd_, SW_HIDE);
                    }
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

void ReminderOverlayWindow::show_reminder(const ReminderEvent& ev, bool fullscreen_breakthrough, bool immediate_anim,
                                          const std::wstring& when, const std::wstring& running) {
    if (!hwnd_) return;
    current_ = ev;
    card_ = PromptCard{};
    card_.badge = strictness_badge_text(ev.strictness);
    card_.meta = when.empty() ? PlatformWin::to_wide(ev.trigger_reason) : when;
    card_.title = PlatformWin::to_wide(ev.title);
    if (!ev.tiny_action.empty()) card_.line = L"First 5 min: " + PlatformWin::to_wide(ev.tiny_action);
    if (!ev.launch_target.empty()) card_.line2 = L"Opens " + PlatformWin::to_wide(ev.launch_target);
    if (running.empty()) {
        card_.buttons = {ev.launch_target.empty() ? L"Start Block" : L"Start & Open", L"Start 5 min", L"Delay 15 min"};
        actions_ = {ReminderAction::StartAndLaunch, ReminderAction::Just5Min, ReminderAction::Reschedule15m};
    } else {
        card_.line2 = running;
        card_.buttons = {L"After This Block", L"Start Now", L"Delay 15 min"};
        actions_ = {ReminderAction::AfterThis, ReminderAction::StartNow, ReminderAction::Reschedule15m};
    }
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
    buttons_.reset(/*focus=*/-1); // it is answered with the mouse: Space or Enter typed elsewhere must not answer it
    last_heartbeat_ms_.store(GetTickCount64());

    if (audio_) {
        audio_->play_async(card_.pad);
        last_pad_ms_ = GetTickCount64();
    }

    over_fullscreen_ = fullscreen_breakthrough;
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
    SetWindowPos(hwnd_, HWND_TOPMOST, pos_.x, pos_.y, px_w_, px_h_, SWP_SHOWWINDOW | SWP_NOACTIVATE);
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    window_shown_ = true;
    SetTimer(hwnd_, kTimerTopmostId, 500, nullptr);
    if (animate) start_anim_timer();
}

void ReminderOverlayWindow::hide_reminder(bool immediate) {
    if (!hwnd_) return;
    visible_ = false;
    pending_fs_breakthrough_ = false;
    buttons_.reset(/*focus=*/-1);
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
    if (visible_) raise();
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
        on_action_(ev, actions_[static_cast<size_t>(button)]);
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
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_TIMER:
        if (is_anim_timer(wp)) {
            step_animation();
        } else if (wp == kTimerFsBreakthroughId && pending_fs_breakthrough_) {
            if (PlatformWin::is_exclusive_fullscreen()) PlatformWin::breakthrough_exclusive_fullscreen();
            present_now(false);
        } else if (wp == kTimerTopmostId && visible_) {
            last_heartbeat_ms_.store(GetTickCount64());
            if (stalled_.exchange(false)) ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
            raise();
            // A full-screen game started over the unanswered card
            if (over_fullscreen_ && !pending_fs_breakthrough_ && PlatformWin::is_exclusive_fullscreen()) {
                pending_fs_breakthrough_ = true;
                SetTimer(hwnd_, kTimerFsBreakthroughId, 5000, nullptr);
            }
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
    const D2D1_ROUNDED_RECT shape = D2D1::RoundedRect(r, kCtlRadius, kCtlRadius);
    brush_->SetColor(primary ? kPrimary : kButton);
    dc_rt_->FillRoundedRectangle(shape, brush_.Get());
    if (buttons_.pressed(idx) || buttons_.hovered(idx)) {
        brush_->SetColor(buttons_.pressed(idx) ? rgba(0, 8, 22, 0.24f) : rgba(255, 255, 255, 0.07f));
        dc_rt_->FillRoundedRectangle(shape, brush_.Get());
    }
    if (buttons_.focused(idx)) {
        brush_->SetColor(kFocusRing);
        dc_rt_->DrawRoundedRectangle(inset_rrect(r, kCtlRadius, 1.5f), brush_.Get(), 1.5f);
    }
    brush_->SetColor(primary ? kOnPrimary : kTextPrimary);
    dc_rt_->DrawTextW(label.c_str(), static_cast<UINT32>(label.size()), fmt_small_center_.Get(), r, brush_.Get());
    buttons_.add(r, std::move(on_click));
}

void ReminderOverlayWindow::render_layered() {
    present(pos_, px_w_, px_h_, anim_.opacity(), [this](ID2D1RenderTarget* rt) { draw_panel(rt); });
}

void ReminderOverlayWindow::draw_panel(ID2D1RenderTarget* rt) {
    const D2D1_RECT_F pr = panel_rect_dip();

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

    brush_->SetColor(kPanel);
    rt->FillRoundedRectangle(D2D1::RoundedRect(pr, kCardRadius, kCardRadius), brush_.Get());

    // What kind of card this is and when; the name; its details
    const float l = pr.left + kPad, r = pr.right - kPad;
    float y = pr.top + kPad;
    const D2D1_RECT_F badge = D2D1::RectF(l, y, l + overlay_text_w(dwrite_, fmt_small_center_.Get(), card_.badge) + 20.0f, y + kPillH);
    brush_->SetColor(D2D1_COLOR_F{kAccent.r, kAccent.g, kAccent.b, 0.17f});
    rt->FillRoundedRectangle(D2D1::RoundedRect(badge, kCtlRadius, kCtlRadius), brush_.Get());
    brush_->SetColor(kAccent);
    rt->DrawTextW(card_.badge.c_str(), static_cast<UINT32>(card_.badge.size()), fmt_small_center_.Get(), badge, brush_.Get());
    const size_t in_row = card_.buttons.size() - (card_.last_in_corner ? 1 : 0);
    float meta_r = r;
    if (card_.last_in_corner) {
        constexpr float kCornerH = 30.0f;
        const float left = r - overlay_text_w(dwrite_, fmt_small_center_.Get(), card_.buttons.back()) - 28.0f, mid = y + kPillH * 0.5f;
        draw_btn(D2D1::RectF(left, mid - kCornerH * 0.5f, r, mid + kCornerH * 0.5f), card_.buttons.back(), false, [this, in_row]() { press(static_cast<int>(in_row)); });
        meta_r = left - kGapTight;
    }
    overlay_cap(rt, brush_.Get(), card_.meta, badge.right + kGapTight, y + (kPillH - kCap13) * 0.5f, meta_r, fmt_small_.Get(), kTextSecondary);
    y += kPillH + kGapPart;
    y = overlay_cap(rt, brush_.Get(), card_.title, l, y, r, fmt_h1_.Get(), kTextPrimary) + kUnderTitle;
    const std::wstring& first = card_.line.empty() ? card_.line2 : card_.line;
    y = overlay_cap(rt, brush_.Get(), first, l, y, r, fmt_body_.Get(), kTextPrimary) + kGapItem;
    if (!card_.line.empty()) overlay_cap(rt, brush_.Get(), card_.line2, l, y, r, fmt_small_.Get(), kTextSecondary);

    // Equal buttons over the whole width
    const float n = static_cast<float>(std::max<size_t>(1, in_row)), by = pr.bottom - kPad - kButtonH;
    const float bw = std::floor((r - l - kGapTight * (n - 1.0f)) / n);
    float x = l;
    for (size_t i = 0; i < in_row; ++i) {
        const float right = i + 1 == in_row ? r : x + bw;
        draw_btn(D2D1::RectF(x, by, right, by + kButtonH), card_.buttons[i], i == 0, [this, i]() { press(static_cast<int>(i)); });
        x += bw + kGapTight;
    }
}

} // namespace lucent::win
