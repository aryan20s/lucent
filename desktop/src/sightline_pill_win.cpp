#include "sightline_pill_win.hpp"
#include "platform_win.hpp"
#include "theme.hpp"

#include <windowsx.h>

#include <algorithm>
#include <cmath>

namespace lucent::win {

using namespace lucent::ui::theme;

namespace {

constexpr UINT_PTR kTimerAnimId = 201;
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

// macOS Crisp Pill physics
constexpr float kSpringResponse = 0.33f;
constexpr float kSpringDamping  = 0.76f;
constexpr float kFadeInDur      = 0.14f;
constexpr float kExitDur        = 0.18f;
constexpr float kTwoPi          = 6.283185307f;

} // namespace

SightlinePillWindow::~SightlinePillWindow() {
    destroy();
}

bool SightlinePillWindow::animations_enabled() const noexcept {
    BOOL enabled = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) {
        return enabled != FALSE;
    }
    return true;
}

D2D1_RECT_F SightlinePillWindow::pill_rect_dip() const noexcept {
    return D2D1::RectF(kCanvasPadL, kCanvasPadT, kCanvasPadL + pill_w_dip_, kCanvasPadT + kPillDipH);
}

bool SightlinePillWindow::create(
    HINSTANCE hInstance, ID2D1Factory* d2d, IDWriteFactory* dwrite, std::function<void()> on_click) {
    d2d_ = d2d;
    dwrite_ = dwrite;
    on_click_ = std::move(on_click);

    LARGE_INTEGER fq{};
    QueryPerformanceFrequency(&fq);
    qpc_freq_ = std::max<int64_t>(1, fq.QuadPart);

    auto make_fmt = [&](Microsoft::WRL::ComPtr<IDWriteTextFormat>& out, DWRITE_TEXT_ALIGNMENT align) -> bool {
        if (FAILED(dwrite_->CreateTextFormat(
                kPrimaryFont, nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"en-US", out.GetAddressOf()))) {
            return false;
        }
        out->SetTextAlignment(align);
        out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        Microsoft::WRL::ComPtr<IDWriteInlineObject> ellipsis;
        dwrite_->CreateEllipsisTrimmingSign(out.Get(), ellipsis.GetAddressOf());
        out->SetTrimming(&trim, ellipsis.Get());
        return true;
    };

    if (!make_fmt(fmt_title_, DWRITE_TEXT_ALIGNMENT_LEADING)) return false;
    if (!make_fmt(fmt_timing_, DWRITE_TEXT_ALIGNMENT_TRAILING)) return false;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &SightlinePillWindow::wnd_proc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"LucentSightlinePillV2";
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
        wc.lpszClassName,
        L"Sightline",
        WS_POPUP,
        0, 0, 208, 62,
        nullptr, nullptr, hInstance, this);
    if (!hwnd_) return false;

    dpi_ = static_cast<float>(GetDpiForWindow(hwnd_));
    if (dpi_ < 72.0f) dpi_ = 96.0f;

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        dpi_, dpi_);
    if (FAILED(d2d_->CreateDCRenderTarget(&props, dc_rt_.GetAddressOf()))) {
        return false;
    }
    dc_rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    dc_rt_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    if (FAILED(dc_rt_->CreateSolidColorBrush(kTextPrimary, brush_.GetAddressOf()))) {
        return false;
    }

    remeasure_layout();
    position_corner();
    return true;
}

void SightlinePillWindow::destroy() {
    if (hwnd_) {
        KillTimer(hwnd_, kTimerAnimId);
    }
    brush_.Reset();
    dc_rt_.Reset();
    fmt_title_.Reset();
    fmt_timing_.Reset();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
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

    const float scale = dpi_ / 96.0f;
    const float total_dip_w = kCanvasPadL + pill_w_dip_ + kCanvasPadR;
    const float total_dip_h = kCanvasPadT + kPillDipH + kCanvasPadB;
    px_w_ = std::max(1, static_cast<int>(std::round(total_dip_w * scale)));
    px_h_ = std::max(1, static_cast<int>(std::round(total_dip_h * scale)));
}

void SightlinePillWindow::position_corner() {
    if (!hwnd_) return;
    const RECT wa = PlatformWin::active_monitor_rect(/*work_area=*/true);
    const float scale = dpi_ / 96.0f;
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

    const bool animate = !immediate && animations_enabled();

    if (visible) {
        const bool was_hidden = !want_visible_ && !window_shown_;
        const bool was_exiting = (anim_phase_ == AnimPhase::Out);
        want_visible_ = true;

        remeasure_layout();
        position_corner();

        if (!animate) {
            KillTimer(hwnd_, kTimerAnimId);
            anim_phase_ = AnimPhase::Idle;
            anim_p_ = 1.0f;
            anim_v_ = 0.0f;
            anim_t_ = 1.0f;
            anim_opacity_ = 1.0f;
            render_layered();
            if (!window_shown_) {
                ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
                window_shown_ = true;
            }
            return;
        }

        if (was_hidden || was_exiting) {
            anim_phase_ = AnimPhase::In;
            anim_t_ = 0.0f;
            anim_p_ = 0.0f;
            anim_v_ = 0.0f;
            anim_opacity_ = 0.0f;
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            last_qpc_ = now.QuadPart;
            render_layered();
            if (!window_shown_) {
                ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
                window_shown_ = true;
            }
            SetTimer(hwnd_, kTimerAnimId, 10, nullptr);
        }
    } else {
        want_visible_ = false;
        if (!window_shown_) {
            KillTimer(hwnd_, kTimerAnimId);
            anim_phase_ = AnimPhase::Idle;
            return;
        }
        if (!animate) {
            KillTimer(hwnd_, kTimerAnimId);
            anim_phase_ = AnimPhase::Idle;
            anim_p_ = 0.0f;
            anim_v_ = 0.0f;
            anim_opacity_ = 0.0f;
            ShowWindow(hwnd_, SW_HIDE);
            window_shown_ = false;
            return;
        }
        if (anim_phase_ != AnimPhase::Out) {
            anim_phase_ = AnimPhase::Out;
            anim_t_ = 0.0f;
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            last_qpc_ = now.QuadPart;
            SetTimer(hwnd_, kTimerAnimId, 10, nullptr);
        }
    }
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
    if (anim_phase_ == AnimPhase::Idle) {
        KillTimer(hwnd_, kTimerAnimId);
        return;
    }

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    float dt = static_cast<float>(now.QuadPart - last_qpc_) / static_cast<float>(qpc_freq_);
    last_qpc_ = now.QuadPart;
    dt = std::clamp(dt, 0.001f, 0.05f);
    anim_t_ += dt;

    if (anim_phase_ == AnimPhase::In) {
        const float omega = kTwoPi / kSpringResponse;
        const float k = omega * omega;
        const float c = 2.0f * kSpringDamping * omega;
        const int steps = std::max(1, static_cast<int>(std::ceil(dt / 0.004f)));
        const float h = dt / static_cast<float>(steps);
        for (int i = 0; i < steps; ++i) {
            const float acc = -k * (anim_p_ - 1.0f) - c * anim_v_;
            anim_v_ += acc * h;
            anim_p_ += anim_v_ * h;
        }
        const float fu = std::min(1.0f, anim_t_ / kFadeInDur);
        anim_opacity_ = 1.0f - (1.0f - fu) * (1.0f - fu) * (1.0f - fu);

        if (std::abs(anim_p_ - 1.0f) < 0.0008f && std::abs(anim_v_) < 0.004f && fu >= 1.0f) {
            anim_p_ = 1.0f;
            anim_v_ = 0.0f;
            anim_opacity_ = 1.0f;
            anim_phase_ = AnimPhase::Idle;
            KillTimer(hwnd_, kTimerAnimId);
        }
        render_layered();
    } else if (anim_phase_ == AnimPhase::Out) {
        const float u = std::min(1.0f, anim_t_ / kExitDur);
        anim_opacity_ = std::max(0.0f, 1.0f - std::pow(u, 1.6f));
        render_layered();
        if (u >= 1.0f) {
            anim_p_ = 0.0f;
            anim_v_ = 0.0f;
            anim_opacity_ = 0.0f;
            anim_phase_ = AnimPhase::Idle;
            KillTimer(hwnd_, kTimerAnimId);
            ShowWindow(hwnd_, SW_HIDE);
            window_shown_ = false;
        }
    }
}

LRESULT CALLBACK SightlinePillWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    SightlinePillWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
        self = static_cast<SightlinePillWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<SightlinePillWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->handle_message(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT SightlinePillWindow::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_TIMER:
        if (wp == kTimerAnimId) {
            step_animation();
            return 0;
        }
        return 0;
    case WM_DPICHANGED: {
        dpi_ = static_cast<float>(std::max<UINT>(96, HIWORD(wp)));
        if (dc_rt_) dc_rt_->SetDpi(dpi_, dpi_);
        remeasure_layout();
        position_corner();
        if (window_shown_) render_layered();
        return 0;
    }
    case WM_LBUTTONUP: {
        if (want_visible_ && on_click_) {
            const float inv = 96.0f / std::max(96.0f, dpi_);
            const float x = static_cast<float>(GET_X_LPARAM(lp)) * inv;
            const float y = static_cast<float>(GET_Y_LPARAM(lp)) * inv;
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
    if (!hwnd_ || !dc_rt_ || !brush_) return;

    HDC hdc_screen = GetDC(nullptr);
    HDC hdc_mem = CreateCompatibleDC(hdc_screen);

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = px_w_;
    bi.bmiHeader.biHeight = -px_h_; // top-down premultiplied ARGB
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP hbm = CreateDIBSection(hdc_mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!hbm) {
        DeleteDC(hdc_mem);
        ReleaseDC(nullptr, hdc_screen);
        return;
    }
    HGDIOBJ old = SelectObject(hdc_mem, hbm);

    RECT bind_rc{0, 0, px_w_, px_h_};
    if (SUCCEEDED(dc_rt_->BindDC(hdc_mem, &bind_rc))) {
        const D2D1_RECT_F pr = pill_rect_dip();
        const float rad = (pr.bottom - pr.top) * 0.5f;
        const D2D1_ROUNDED_RECT pill = D2D1::RoundedRect(pr, rad, rad);

        // macOS Crisp transform: Scale Pop + Drop (entrance) / Slide to Edge (exit), top-right anchor
        float tx = 0.0f, ty = 0.0f, sc = 1.0f;
        if (anim_phase_ == AnimPhase::In) {
            const float inv = 1.0f - anim_p_;
            sc = 0.84f + 0.16f * anim_p_;
            ty = -14.0f * inv;
        } else if (anim_phase_ == AnimPhase::Out) {
            const float u = std::clamp(anim_t_ / kExitDur, 0.0f, 1.0f);
            const float ease_in = u * u * (2.2f - 1.2f * u);
            const float ease_cubic = u * u * u;
            tx = 30.0f * ease_cubic;
            ty = -10.0f * ease_cubic;
            sc = 1.0f - 0.08f * ease_in;
        }

        const D2D1_POINT_2F origin = D2D1::Point2F(pr.right, pr.top);
        const D2D1::Matrix3x2F xform =
            D2D1::Matrix3x2F::Scale(sc, sc, origin) *
            D2D1::Matrix3x2F::Translation(tx, ty);

        dc_rt_->BeginDraw();
        dc_rt_->SetTransform(D2D1::Matrix3x2F::Identity());
        dc_rt_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        dc_rt_->SetTransform(xform);

        // Frosted dark sapphire capsule
        brush_->SetColor(rgba(10, 21, 40, 0.95f));
        dc_rt_->FillRoundedRectangle(pill, brush_.Get());

        // Crisp concentric top-lit outline strictly inside the capsule geometry
        D2D1_GRADIENT_STOP stops[3] = {
            {0.00f, rgba(220, 242, 255, 0.42f)},
            {0.55f, rgba(196, 230, 255, 0.30f)},
            {1.00f, rgba(176, 218, 255, 0.22f)}
        };
        Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> coll;
        Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> rim_grad;
        if (SUCCEEDED(dc_rt_->CreateGradientStopCollection(stops, 3, coll.GetAddressOf())) &&
            SUCCEEDED(dc_rt_->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(0.0f, pr.top), D2D1::Point2F(0.0f, pr.bottom)),
                coll.Get(), rim_grad.GetAddressOf()))) {
            dc_rt_->DrawRoundedRectangle(inset_rrect(pr, rad, 1.0f), rim_grad.Get(), 1.0f);
        } else {
            brush_->SetColor(rgba(182, 224, 255, 0.34f));
            dc_rt_->DrawRoundedRectangle(inset_rrect(pr, rad, 1.0f), brush_.Get(), 1.0f);
        }

        // Clean two-part typography: Title on left, Countdown/Status on right (zero circle dot, zero separators)
        const float text_l = pr.left + kPadH;
        const float text_r = pr.right - kPadH;
        const float timing_reserve = timing_.empty() ? 0.0f : (timing_w_dip_ + kGapTitleTiming);
        const float title_r = std::max(text_l, text_r - timing_reserve);

        if (!title_.empty()) {
            brush_->SetColor(kTextPrimary);
            dc_rt_->DrawTextW(title_.c_str(), static_cast<UINT32>(title_.size()), fmt_title_.Get(),
                              D2D1::RectF(text_l, pr.top, title_r, pr.bottom), brush_.Get());
        }
        if (!timing_.empty()) {
            const D2D1_COLOR_F tcol = is_active_
                ? (is_running_ ? kAccentCyan : kAccentAmber)
                : kAccentAmber;
            brush_->SetColor(tcol);
            dc_rt_->DrawTextW(timing_.c_str(), static_cast<UINT32>(timing_.size()), fmt_timing_.Get(),
                              D2D1::RectF(title_r, pr.top, text_r, pr.bottom), brush_.Get());
        }

        dc_rt_->SetTransform(D2D1::Matrix3x2F::Identity());
        dc_rt_->EndDraw();
    }

    POINT src_pt{0, 0};
    SIZE win_sz{px_w_, px_h_};
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = static_cast<BYTE>(std::clamp(static_cast<int>(std::round(anim_opacity_ * 255.0f)), 0, 255));
    bf.AlphaFormat = AC_SRC_ALPHA;
    UpdateLayeredWindow(hwnd_, hdc_screen, &pos_, &win_sz, hdc_mem, &src_pt, 0, &bf, ULW_ALPHA);

    SelectObject(hdc_mem, old);
    DeleteObject(hbm);
    DeleteDC(hdc_mem);
    ReleaseDC(nullptr, hdc_screen);
}

} // namespace lucent::win
