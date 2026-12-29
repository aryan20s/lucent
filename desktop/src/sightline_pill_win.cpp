#include "sightline_pill_win.hpp"
#include "platform_win.hpp"
#include "theme.hpp"

#include <windowsx.h>

#include <algorithm>
#include <cmath>

namespace lucent::win {

using namespace lucent::ui::theme;
using Microsoft::WRL::ComPtr;

namespace {

constexpr float kPillDipH = 32.0f;
constexpr float kMinPillDipW = 96.0f;
constexpr float kMaxPillDipW = 380.0f;
constexpr float kPadH = 14.0f;
constexpr float kGapTitleTiming = 12.0f;

// Transparent animation canvas padding so spring overshoot & slide-to-edge never clip
constexpr float kCanvasPadL = 12.0f;
constexpr float kCanvasPadT = 18.0f;
constexpr float kCanvasPadR = 36.0f;
constexpr float kCanvasPadB = 12.0f;


} // namespace

SightlinePillWindow::~SightlinePillWindow() {
    destroy();
}


D2D1_RECT_F SightlinePillWindow::pill_rect_dip() const noexcept {
    return D2D1::RectF(kCanvasPadL, kCanvasPadT, kCanvasPadL + pill_w_dip_, kCanvasPadT + kPillDipH);
}

bool SightlinePillWindow::create(
    HINSTANCE hInstance, ID2D1Factory* d2d, IDWriteFactory* dwrite, std::function<void()> on_click) {
    dwrite_ = dwrite;
    on_click_ = std::move(on_click);

    fmt_title_ = make_overlay_text_format(dwrite_, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);
    fmt_timing_ = make_overlay_text_format(dwrite_, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_TRAILING);
    if (!fmt_title_ || !fmt_timing_) return false;

    if (!create_window(hInstance, L"LucentSightlinePillV2", L"Sightline",
                       WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, px_w_, px_h_)) {
        return false;
    }
    if (!create_render_target(d2d)) return false;

    remeasure_layout();
    position_corner();
    return true;
}

void SightlinePillWindow::destroy() {
    destroy_window();
    fmt_title_.Reset();
    fmt_timing_.Reset();
    window_shown_ = false;
}
void SightlinePillWindow::remeasure_layout() {
    auto measure_w = [&](const std::wstring& s, IDWriteTextFormat* fmt) -> float {
        if (!dwrite_ || !fmt || s.empty()) return 0.0f;
        Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
        if (FAILED(dwrite_->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), fmt, 1000.0f, kPillDipH, layout.GetAddressOf()))) {
            return static_cast<float>(s.size()) * 6.8f;
        }
        DWRITE_TEXT_METRICS tm{};
        if (FAILED(layout->GetMetrics(&tm))) return static_cast<float>(s.size()) * 6.8f;
        return std::ceil(tm.widthIncludingTrailingWhitespace);
    };

    const float tw = measure_w(title_, fmt_title_.Get());
    timing_w_dip_ = measure_w(timing_, fmt_timing_.Get());
    const float gap = (!title_.empty() && !timing_.empty()) ? kGapTitleTiming : 0.0f;
    pill_w_dip_ = std::clamp(kPadH * 2.0f + tw + gap + timing_w_dip_, kMinPillDipW, kMaxPillDipW);

    const float scale = dpi_scale();
    const float total_dip_w = kCanvasPadL + pill_w_dip_ + kCanvasPadR;
    const float total_dip_h = kCanvasPadT + kPillDipH + kCanvasPadB;
    px_w_ = std::max(1, static_cast<int>(std::round(total_dip_w * scale)));
    px_h_ = std::max(1, static_cast<int>(std::round(total_dip_h * scale)));
}

void SightlinePillWindow::position_corner() {
    if (!hwnd_) return;
    const RECT wa = PlatformWin::active_monitor_rect(/*work_area=*/true);
    const float scale = dpi_scale();
    const int margin = static_cast<int>(std::round(14.0f * scale));
    const int pad_r_px = static_cast<int>(std::round(kCanvasPadR * scale));
    const int pad_t_px = static_cast<int>(std::round(kCanvasPadT * scale));
    const int pill_w_px = static_cast<int>(std::round((kCanvasPadL + pill_w_dip_) * scale));

    // Align the resting pill's top-right edge cleanly to (wa.right - margin, wa.top + margin)
    pos_.x = wa.right - margin - pill_w_px;
    pos_.y = wa.top + margin - pad_t_px;
    (void)pad_r_px;
}

void SightlinePillWindow::set_visible(bool visible, bool immediate) {
    if (!hwnd_) {
        want_visible_ = visible;
        return;
    }

    const bool animate = !immediate && system_animations_enabled();

    if (visible) {
        const bool was_hidden = !want_visible_ && !window_shown_;
        const bool was_exiting = (anim_.phase() == OverlayAnimator::Phase::Out);
        want_visible_ = true;

        remeasure_layout();
        position_corner();

        if (!animate) {
            stop_anim_timer();
            anim_.snap_shown();
        } else if (was_hidden || was_exiting) {
            anim_.begin_in();
        } else {
            return;
        }
        render_layered();
        if (!window_shown_) {
            ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
            window_shown_ = true;
        }
        if (animate) start_anim_timer();
        return;
    }

    want_visible_ = false;
    if (!window_shown_ || !animate) {
        stop_anim_timer();
        anim_.snap_hidden();
        if (window_shown_) {
            ShowWindow(hwnd_, SW_HIDE);
            window_shown_ = false;
        }
        return;
    }
    anim_.begin_out();
    start_anim_timer();
}

bool SightlinePillWindow::behind_normal_window() const noexcept {
    // Bounded: other programs can reorder windows during the walk
    HWND above = GetWindow(hwnd_, GW_HWNDPREV);
    for (int i = 0; above && i < 1024; ++i, above = GetWindow(above, GW_HWNDPREV)) {
        if (IsWindowVisible(above) && !(GetWindowLongPtrW(above, GWL_EXSTYLE) & WS_EX_TOPMOST)) return true;
    }
    return false;
}

void SightlinePillWindow::keep_on_top() {
    if (!hwnd_ || !want_visible_ || !window_shown_ || !behind_normal_window()) return;
    // The stale topmost style is cleared first, so that setting it again is a real change
    constexpr UINT kFlags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
    SetWindowPos(hwnd_, HWND_NOTOPMOST, 0, 0, 0, 0, kFlags);
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, kFlags);
}

void SightlinePillWindow::update_content(
    const std::wstring& title, const std::wstring& timing, bool is_active, bool is_running) {
    if (title_ == title && timing_ == timing && is_active_ == is_active && is_running_ == is_running) return;
    title_ = title;
    timing_ = timing;
    is_active_ = is_active;
    is_running_ = is_running;
    remeasure_layout();
    position_corner();
    if (hwnd_ && window_shown_) {
        render_layered();
    }
}

void SightlinePillWindow::step_animation() {
    if (anim_.phase() == OverlayAnimator::Phase::Idle) {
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

LRESULT SightlinePillWindow::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_TIMER:
        if (is_anim_timer(wp)) step_animation();
        return 0;
    case WM_DPICHANGED:
        dpi_ = static_cast<float>(std::max<UINT>(96, HIWORD(wp)));
        remeasure_layout();
        position_corner();
        if (window_shown_) render_layered();
        return 0;
    case WM_LBUTTONUP: {
        if (want_visible_ && on_click_) {
            const float x = px_to_dip(GET_X_LPARAM(lp));
            const float y = px_to_dip(GET_Y_LPARAM(lp));
            const D2D1_RECT_F pr = pill_rect_dip();
            if (x >= pr.left && x <= pr.right && y >= pr.top && y <= pr.bottom) {
                on_click_();
            }
        }
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    default:
        return DefWindowProcW(hwnd_, msg, wp, lp);
    }
}

void SightlinePillWindow::render_layered() {
    present(pos_, px_w_, px_h_, anim_.opacity(), [this](ID2D1RenderTarget* rt) { draw_pill(rt); });
}

void SightlinePillWindow::draw_pill(ID2D1RenderTarget* rt) {
    const D2D1_RECT_F pr = pill_rect_dip();
    const float rad = (pr.bottom - pr.top) * 0.5f;
    const D2D1_ROUNDED_RECT pill = D2D1::RoundedRect(pr, rad, rad);

    // Scale Pop + Drop (entrance) / Slide to Edge (exit), top-right anchor
    float tx = 0.0f, ty = 0.0f, sc = 1.0f;
    if (anim_.phase() == OverlayAnimator::Phase::In) {
        sc = 0.84f + 0.16f * anim_.spring();
        ty = -14.0f * (1.0f - anim_.spring());
    } else if (anim_.phase() == OverlayAnimator::Phase::Out) {
        const float u = anim_.exit_progress();
        const float ease_cubic = u * u * u;
        tx = 30.0f * ease_cubic;
        ty = -10.0f * ease_cubic;
        sc = 1.0f - 0.08f * (u * u * (2.2f - 1.2f * u));
    }
    rt->SetTransform(D2D1::Matrix3x2F::Scale(sc, sc, D2D1::Point2F(pr.right, pr.top)) *
                     D2D1::Matrix3x2F::Translation(tx, ty));

    // Frosted dark sapphire capsule
    brush_->SetColor(rgba(10, 21, 40, 0.95f));
    rt->FillRoundedRectangle(pill, brush_.Get());

    // Crisp concentric top-lit outline strictly inside the capsule geometry
    const D2D1_GRADIENT_STOP stops[3] = {
        {0.00f, rgba(220, 242, 255, 0.42f)},
        {0.55f, rgba(196, 230, 255, 0.30f)},
        {1.00f, rgba(176, 218, 255, 0.22f)}
    };
    ComPtr<ID2D1GradientStopCollection> coll;
    ComPtr<ID2D1LinearGradientBrush> rim_grad;
    if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 3, coll.GetAddressOf())) &&
        SUCCEEDED(rt->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(0.0f, pr.top), D2D1::Point2F(0.0f, pr.bottom)),
            coll.Get(), rim_grad.GetAddressOf()))) {
        rt->DrawRoundedRectangle(inset_rrect(pr, rad, 1.0f), rim_grad.Get(), 1.0f);
    } else {
        brush_->SetColor(rgba(182, 224, 255, 0.34f));
        rt->DrawRoundedRectangle(inset_rrect(pr, rad, 1.0f), brush_.Get(), 1.0f);
    }

    // Two-part typography: title on the left, countdown / status on the right
    const float text_l = pr.left + kPadH;
    const float text_r = pr.right - kPadH;
    const float timing_reserve = timing_.empty() ? 0.0f : (timing_w_dip_ + kGapTitleTiming);
    const float title_r = std::max(text_l, text_r - timing_reserve);

    if (!title_.empty()) {
        brush_->SetColor(kTextPrimary);
        rt->DrawTextW(title_.c_str(), static_cast<UINT32>(title_.size()), fmt_title_.Get(),
                      D2D1::RectF(text_l, pr.top, title_r, pr.bottom), brush_.Get());
    }
    if (!timing_.empty()) {
        brush_->SetColor(is_active_ && is_running_ ? kAccentCyan : kAccentAmber);
        rt->DrawTextW(timing_.c_str(), static_cast<UINT32>(timing_.size()), fmt_timing_.Get(),
                      D2D1::RectF(title_r, pr.top, text_r, pr.bottom), brush_.Get());
    }
}

} // namespace lucent::win