#include "guard_overlay_win.hpp"
#include "platform_win.hpp"
#include "theme.hpp"

#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace lucent::win {

using namespace lucent::ui::theme;
using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT_PTR kTimerGuardAnimId = 5101;
constexpr float kSpringResponse = 0.34f;
constexpr float kSpringDamping  = 0.76f;
constexpr float kFadeInDur      = 0.14f;
constexpr float kExitDur        = 0.18f;

float ease_out_cubic(float t) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    const float u = 1.0f - t;
    return 1.0f - u * u * u;
}

float ease_in_quad(float t) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t;
}

bool sys_animations_on() noexcept {
    BOOL en = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &en, 0)) return en != FALSE;
    return true;
}

int64_t qpc_now() noexcept {
    LARGE_INTEGER li{};
    QueryPerformanceCounter(&li);
    return li.QuadPart;
}

RECT visible_window_bounds(HWND target) {
    RECT rc{};
    if (target && IsWindow(target)) {
        if (SUCCEEDED(DwmGetWindowAttribute(target, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc))) &&
            (rc.right - rc.left) > 40 && (rc.bottom - rc.top) > 40) {
            return rc;
        }
        if (GetWindowRect(target, &rc) && (rc.right - rc.left) > 40 && (rc.bottom - rc.top) > 40) {
            return rc;
        }
    }
    return PlatformWin::active_monitor_rect(true);
}

} // namespace

GuardOverlayWindow::~GuardOverlayWindow() {
    destroy();
}

bool GuardOverlayWindow::create(HINSTANCE hInstance, ID2D1Factory* d2d_factory, IDWriteFactory* dwrite, ActionCallback on_action) {
    d2d_factory_ = d2d_factory;
    dwrite_ = dwrite;
    on_action_ = std::move(on_action);

    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    qpc_freq_ = std::max<int64_t>(1, freq.QuadPart);

    auto mk_fmt = [&](float sz, DWRITE_FONT_WEIGHT w, DWRITE_TEXT_ALIGNMENT a, ComPtr<IDWriteTextFormat>& out) {
        dwrite_->CreateTextFormat(L"Segoe UI", nullptr, w, DWRITE_FONT_STYLE_NORMAL,
                                  DWRITE_FONT_STRETCH_NORMAL, sz, L"en-us", &out);
        if (out) {
            out->SetTextAlignment(a);
            out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            out->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        }
    };
    mk_fmt(11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, fmt_badge_);
    mk_fmt(21.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, fmt_title_);
    mk_fmt(13.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, fmt_body_);
    mk_fmt(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, fmt_btn_);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &GuardOverlayWindow::wnd_proc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"LucentGuardShieldWin";
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
        wc.lpszClassName, L"Lucent Guard",
        WS_POPUP,
        0, 0, 10, 10,
        nullptr, nullptr, hInstance, this);
    return hwnd_ != nullptr;
}

void GuardOverlayWindow::destroy() {
    stop_anim_timer();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    visible_ = false;
    anim_state_ = AnimState::Hidden;
    blur_pixels_.clear();
}

void GuardOverlayWindow::capture_and_blur_rect(RECT screen_rc) {
    blur_pixels_.clear();
    blur_w_ = 0;
    blur_h_ = 0;

    const int src_w = std::max(1, static_cast<int>(screen_rc.right - screen_rc.left));
    const int src_h = std::max(1, static_cast<int>(screen_rc.bottom - screen_rc.top));

    HDC hscr = GetDC(nullptr);
    HDC hmem = CreateCompatibleDC(hscr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = src_w;
    bi.bmiHeader.biHeight = -src_h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP hbm = CreateDIBSection(hscr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!hbm || !bits) {
        if (hbm) DeleteObject(hbm);
        DeleteDC(hmem);
        ReleaseDC(nullptr, hscr);
        return;
    }

    HGDIOBJ old = SelectObject(hmem, hbm);
    BitBlt(hmem, 0, 0, src_w, src_h, hscr, screen_rc.left, screen_rc.top, SRCCOPY | CAPTUREBLT);

    // 1. Exact 8x box downscale (1920x1080 -> 240x135)
    constexpr int kDown = 8;
    const int dw = std::max(8, (src_w + kDown - 1) / kDown);
    const int dh = std::max(8, (src_h + kDown - 1) / kDown);
    std::vector<float> buf_r(static_cast<size_t>(dw * dh), 0.0f);
    std::vector<float> buf_g(static_cast<size_t>(dw * dh), 0.0f);
    std::vector<float> buf_b(static_cast<size_t>(dw * dh), 0.0f);

    const auto* src_px = static_cast<const uint32_t*>(bits);
    for (int y = 0; y < dh; ++y) {
        const int y0 = y * kDown;
        const int y1 = std::min(src_h, y0 + kDown);
        for (int x = 0; x < dw; ++x) {
            const int x0 = x * kDown;
            const int x1 = std::min(src_w, x0 + kDown);
            float sr = 0.0f, sg = 0.0f, sb = 0.0f;
            int cnt = 0;
            for (int sy = y0; sy < y1; ++sy) {
                const uint32_t* row = src_px + static_cast<size_t>(sy) * static_cast<size_t>(src_w);
                for (int sx = x0; sx < x1; ++sx) {
                    const uint32_t p = row[sx];
                    sb += static_cast<float>(p & 0xFFu);
                    sg += static_cast<float>((p >> 8) & 0xFFu);
                    sr += static_cast<float>((p >> 16) & 0xFFu);
                    ++cnt;
                }
            }
            const float inv = cnt > 0 ? (1.0f / static_cast<float>(cnt)) : 0.0f;
            const size_t idx = static_cast<size_t>(y * dw + x);
            buf_r[idx] = sr * inv;
            buf_g[idx] = sg * inv;
            buf_b[idx] = sb * inv;
        }
    }

    SelectObject(hmem, old);
    DeleteObject(hbm);
    DeleteDC(hmem);
    ReleaseDC(nullptr, hscr);

    // 2. Separable 4px Gaussian blur (sigma = 4.0 on 8x downscaled buffer => ~32px effective blur!)
    constexpr float kSigma = 4.0f;
    constexpr int kRadius = 12;
    float kernel[kRadius * 2 + 1]{};
    float ksum = 0.0f;
    for (int i = -kRadius; i <= kRadius; ++i) {
        const float w = std::exp(-static_cast<float>(i * i) / (2.0f * kSigma * kSigma));
        kernel[i + kRadius] = w;
        ksum += w;
    }
    for (float& w : kernel) w /= ksum;

    std::vector<float> tmp_r(buf_r.size(), 0.0f);
    std::vector<float> tmp_g(buf_g.size(), 0.0f);
    std::vector<float> tmp_b(buf_b.size(), 0.0f);

    // Horizontal pass
    for (int y = 0; y < dh; ++y) {
        const size_t row = static_cast<size_t>(y * dw);
        for (int x = 0; x < dw; ++x) {
            float r = 0.0f, g = 0.0f, b = 0.0f;
            for (int k = -kRadius; k <= kRadius; ++k) {
                const int sx = std::clamp(x + k, 0, dw - 1);
                const float wt = kernel[k + kRadius];
                r += buf_r[row + static_cast<size_t>(sx)] * wt;
                g += buf_g[row + static_cast<size_t>(sx)] * wt;
                b += buf_b[row + static_cast<size_t>(sx)] * wt;
            }
            tmp_r[row + static_cast<size_t>(x)] = r;
            tmp_g[row + static_cast<size_t>(x)] = g;
            tmp_b[row + static_cast<size_t>(x)] = b;
        }
    }

    // Vertical pass + pack premultiplied BGRA (opaque 255 alpha)
    blur_w_ = dw;
    blur_h_ = dh;
    blur_pixels_.resize(static_cast<size_t>(dw * dh));
    for (int y = 0; y < dh; ++y) {
        for (int x = 0; x < dw; ++x) {
            float r = 0.0f, g = 0.0f, b = 0.0f;
            for (int k = -kRadius; k <= kRadius; ++k) {
                const int sy = std::clamp(y + k, 0, dh - 1);
                const float wt = kernel[k + kRadius];
                const size_t idx = static_cast<size_t>(sy * dw + x);
                r += tmp_r[idx] * wt;
                g += tmp_g[idx] * wt;
                b += tmp_b[idx] * wt;
            }
            const uint32_t rb = static_cast<uint32_t>(std::clamp(r, 0.0f, 255.0f));
            const uint32_t gb = static_cast<uint32_t>(std::clamp(g, 0.0f, 255.0f));
            const uint32_t bb = static_cast<uint32_t>(std::clamp(b, 0.0f, 255.0f));
            blur_pixels_[static_cast<size_t>(y * dw + x)] = (0xFFu << 24) | (rb << 16) | (gb << 8) | bb;
        }
    }
}

void GuardOverlayWindow::show_shield(const GuardShieldEvent& ev, bool immediate_anim) {
    if (!hwnd_) return;
    // Hide briefly before capturing the blocked window underneath so we never blur our own card
    ShowWindow(hwnd_, SW_HIDE);

    current_ = ev;
    visible_ = true;
    hovered_btn_ = -1;
    pressed_btn_ = -1;
    focused_btn_ = 0;
    tracking_mouse_ = false;

    btn_visible_[0] = true;
    btn_visible_[1] = ev.appeal_enabled;
    btn_visible_[2] = true;

    RECT target_rc = visible_window_bounds(ev.blocked_hwnd);
    HMONITOR mon = (ev.blocked_hwnd && IsWindow(ev.blocked_hwnd))
        ? MonitorFromWindow(ev.blocked_hwnd, MONITOR_DEFAULTTONEAREST)
        : MonitorFromRect(&target_rc, MONITOR_DEFAULTTONEAREST);
    RECT work_rc = PlatformWin::active_monitor_rect(true);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (mon && GetMonitorInfoW(mon, &mi)) {
        work_rc = mi.rcWork;
    }

    // Clamp to monitor bounds and ensure large enough to comfortably frame the Guard Shield card
    target_rc.left = std::max(target_rc.left, work_rc.left);
    target_rc.top = std::max(target_rc.top, work_rc.top);
    target_rc.right = std::min(target_rc.right, work_rc.right);
    target_rc.bottom = std::min(target_rc.bottom, work_rc.bottom);

    dpi_ = static_cast<float>(GetDpiForWindow(hwnd_));
    if (dpi_ < 72.0f) dpi_ = 96.0f;
    const float sc = dpi_ / 96.0f;

    const int min_w_px = static_cast<int>(std::ceil((kCardW + 48.0f) * sc));
    const int min_h_px = static_cast<int>(std::ceil((kCardH + 48.0f) * sc));
    int w_px = static_cast<int>(target_rc.right - target_rc.left);
    int h_px = static_cast<int>(target_rc.bottom - target_rc.top);
    if (w_px < min_w_px) {
        const int cx = (target_rc.left + target_rc.right) / 2;
        target_rc.left = std::clamp(cx - min_w_px / 2, static_cast<int>(work_rc.left), std::max<int>(work_rc.left, work_rc.right - min_w_px));
        target_rc.right = target_rc.left + min_w_px;
        w_px = min_w_px;
    }
    if (h_px < min_h_px) {
        const int cy = (target_rc.top + target_rc.bottom) / 2;
        target_rc.top = std::clamp(cy - min_h_px / 2, static_cast<int>(work_rc.top), std::max<int>(work_rc.top, work_rc.bottom - min_h_px));
        target_rc.bottom = target_rc.top + min_h_px;
        h_px = min_h_px;
    }

    overlay_w_dip_ = static_cast<float>(w_px) / sc;
    overlay_h_dip_ = static_cast<float>(h_px) / sc;

    // Capture the exact blocked window pixels and apply 8x downscale + 4px Gaussian blur (~32px)!
    capture_and_blur_rect(target_rc);

    SetWindowPos(hwnd_, HWND_TOPMOST, target_rc.left, target_rc.top, w_px, h_px, SWP_SHOWWINDOW);
    SetForegroundWindow(hwnd_);

    if (immediate_anim || !sys_animations_on()) {
        stop_anim_timer();
        anim_state_ = AnimState::Idle;
        spring_pos_ = 1.0f;
        spring_vel_ = 0.0f;
        anim_elapsed_ = 1.0f;
        paint_layered();
    } else {
        anim_state_ = AnimState::Entering;
        spring_pos_ = 0.0f;
        spring_vel_ = 0.0f;
        anim_elapsed_ = 0.0f;
        last_qpc_ = qpc_now();
        paint_layered();
        start_anim_timer();
    }
}

void GuardOverlayWindow::dismiss(bool immediate) {
    if (!visible_ || !hwnd_) return;
    visible_ = false;
    if (immediate || !sys_animations_on()) {
        stop_anim_timer();
        anim_state_ = AnimState::Hidden;
        ShowWindow(hwnd_, SW_HIDE);
        return;
    }
    anim_state_ = AnimState::Exiting;
    anim_elapsed_ = 0.0f;
    last_qpc_ = qpc_now();
    start_anim_timer();
}

void GuardOverlayWindow::start_anim_timer() {
    if (hwnd_ && !anim_timer_on_) {
        SetTimer(hwnd_, kTimerGuardAnimId, 8, nullptr);
        anim_timer_on_ = true;
    }
}

void GuardOverlayWindow::stop_anim_timer() {
    if (hwnd_ && anim_timer_on_) {
        KillTimer(hwnd_, kTimerGuardAnimId);
        anim_timer_on_ = false;
    }
}

void GuardOverlayWindow::step_animation() {
    const int64_t now = qpc_now();
    const float dt = std::clamp(static_cast<float>(now - last_qpc_) / static_cast<float>(qpc_freq_), 0.001f, 0.04f);
    last_qpc_ = now;
    anim_elapsed_ += dt;

    if (anim_state_ == AnimState::Entering) {
        const float omega = 2.0f * 3.14159265f / kSpringResponse;
        const float acc = -(omega * omega) * (spring_pos_ - 1.0f) - 2.0f * kSpringDamping * omega * spring_vel_;
        spring_vel_ += acc * dt;
        spring_pos_ += spring_vel_ * dt;

        if (std::abs(spring_pos_ - 1.0f) < 0.0015f && std::abs(spring_vel_) < 0.015f && anim_elapsed_ >= kFadeInDur) {
            spring_pos_ = 1.0f;
            spring_vel_ = 0.0f;
            anim_state_ = AnimState::Idle;
            stop_anim_timer();
        }
        paint_layered();
    } else if (anim_state_ == AnimState::Exiting) {
        if (anim_elapsed_ >= kExitDur) {
            stop_anim_timer();
            anim_state_ = AnimState::Hidden;
            ShowWindow(hwnd_, SW_HIDE);
            return;
        }
        paint_layered();
    } else {
        stop_anim_timer();
    }
}

bool GuardOverlayWindow::pt_in_rect(float x, float y, D2D1_RECT_F r) noexcept {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

int GuardOverlayWindow::hit_test_button(float x_dip, float y_dip) const noexcept {
    for (int i = 0; i < 3; ++i) {
        if (btn_visible_[i] && pt_in_rect(x_dip, y_dip, btn_rects_[i])) return i;
    }
    return -1;
}

void GuardOverlayWindow::invoke_action(GuardShieldAction act) {
    GuardShieldEvent ev = current_;
    dismiss();
    if (on_action_) on_action_(ev, act);
}

void GuardOverlayWindow::paint_layered() {
    if (!hwnd_ || !d2d_factory_) return;

    float scale = 1.0f, offset_y = 0.0f, alpha = 1.0f;
    if (anim_state_ == AnimState::Entering) {
        const float p = spring_pos_;
        scale = 0.90f + 0.10f * p;
        offset_y = -16.0f * (1.0f - p);
        alpha = ease_out_cubic(anim_elapsed_ / kFadeInDur);
    } else if (anim_state_ == AnimState::Exiting) {
        const float t = ease_in_quad(anim_elapsed_ / kExitDur);
        scale = 1.0f - 0.06f * t;
        offset_y = 10.0f * t;
        alpha = 1.0f - t;
    }
    alpha = std::clamp(alpha, 0.0f, 1.0f);

    const float sc = dpi_ / 96.0f;
    const int w_px = std::max(1, static_cast<int>(std::round(overlay_w_dip_ * sc)));
    const int h_px = std::max(1, static_cast<int>(std::round(overlay_h_dip_ * sc)));

    HDC screen_dc = GetDC(nullptr);
    HDC mem_dc = CreateCompatibleDC(screen_dc);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w_px;
    bmi.bmiHeader.biHeight = -h_px;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old_bmp = SelectObject(mem_dc, dib);

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        dpi_, dpi_);

    ComPtr<ID2D1DCRenderTarget> dc_rt;
    if (SUCCEEDED(d2d_factory_->CreateDCRenderTarget(&props, &dc_rt))) {
        RECT bind_rc{0, 0, w_px, h_px};
        if (SUCCEEDED(dc_rt->BindDC(mem_dc, &bind_rc))) {
            dc_rt->BeginDraw();
            dc_rt->Clear(D2D1::ColorF(0, 0, 0, 0));
            render_into(dc_rt.Get(), overlay_w_dip_, overlay_h_dip_, scale, offset_y, alpha);
            dc_rt->EndDraw();
        }
    }

    RECT wr{};
    GetWindowRect(hwnd_, &wr);
    POINT dst{wr.left, wr.top};
    SIZE sz{w_px, h_px};
    POINT src{0, 0};
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = static_cast<BYTE>(std::clamp(alpha * 255.0f, 0.0f, 255.0f));
    bf.AlphaFormat = AC_SRC_ALPHA;
    UpdateLayeredWindow(hwnd_, screen_dc, &dst, &sz, mem_dc, &src, 0, &bf, ULW_ALPHA);

    SelectObject(mem_dc, old_bmp);
    DeleteObject(dib);
    DeleteDC(mem_dc);
    ReleaseDC(nullptr, screen_dc);
}

void GuardOverlayWindow::render_into(ID2D1RenderTarget* rt, float w_dip, float h_dip, float scale, float offset_y, float /*alpha*/) {
    ComPtr<ID2D1SolidColorBrush> br;
    rt->CreateSolidColorBrush(kTextPrimary, &br);
    if (!br) return;

    D2D1_RECT_F full = D2D1::RectF(0.0f, 0.0f, w_dip, h_dip);

    // Layer 1: Strong ~32px blurred window backdrop covering the entire blocked app!
    if (blur_w_ > 0 && blur_h_ > 0 && !blur_pixels_.empty()) {
        ComPtr<ID2D1Bitmap> blur_bmp;
        D2D1_BITMAP_PROPERTIES bprops = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (SUCCEEDED(rt->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(blur_w_), static_cast<UINT32>(blur_h_)),
                                       blur_pixels_.data(),
                                       static_cast<UINT32>(blur_w_ * 4),
                                       &bprops, &blur_bmp)) && blur_bmp) {
            rt->DrawBitmap(blur_bmp.Get(), full, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
    } else {
        br->SetColor(rgba(8, 15, 28, 0.92f));
        rt->FillRectangle(full, br.Get());
    }

    // Subtle dark sapphire frosted tint + crisp edge rim over the blurred app
    br->SetColor(rgba(6, 13, 26, 0.42f));
    rt->FillRectangle(full, br.Get());
    br->SetColor(rgba(164, 206, 255, 0.22f));
    rt->DrawRectangle(D2D1::RectF(0.5f, 0.5f, w_dip - 0.5f, h_dip - 0.5f), br.Get(), 1.0f);

    // Layer 2: Existing Guard Shield dialog floating cleanly centered above the blur!
    const float cx = w_dip * 0.5f;
    const float cy = h_dip * 0.5f;
    rt->SetTransform(
        D2D1::Matrix3x2F::Scale(scale, scale, D2D1::Point2F(cx, cy)) *
        D2D1::Matrix3x2F::Translation(0.0f, offset_y));

    D2D1_RECT_F card = D2D1::RectF(
        std::floor(cx - kCardW * 0.5f), std::floor(cy - kCardH * 0.5f),
        std::floor(cx + kCardW * 0.5f), std::floor(cy + kCardH * 0.5f));

    // Soft elevation shadow
    for (int i = 3; i >= 1; --i) {
        const float exp = static_cast<float>(i) * 4.0f;
        D2D1_RECT_F sh = D2D1::RectF(card.left - exp, card.top - exp + 6.0f, card.right + exp, card.bottom + exp + 6.0f);
        br->SetColor(rgba(2, 6, 14, 0.18f));
        rt->FillRoundedRectangle(D2D1::RoundedRect(sh, 16.0f + exp * 0.5f, 16.0f + exp * 0.5f), br.Get());
    }

    // Dark sapphire modal surface
    br->SetColor(rgba(14, 24, 42, 0.96f));
    rt->FillRoundedRectangle(D2D1::RoundedRect(card, 14.0f, 14.0f), br.Get());
    br->SetColor(rgba(164, 206, 255, 0.36f));
    rt->DrawRoundedRectangle(inset_rrect(card, 14.0f, 1.2f), br.Get(), 1.2f);

    // Top badge (+ optional "Audio muted" pill)
    const std::wstring badge = PlatformWin::to_wide(current_.badge_label.empty() ? "Guard" : current_.badge_label);
    const float bw = std::clamp(static_cast<float>(badge.size()) * 7.8f + 22.0f, 76.0f, 148.0f);
    D2D1_RECT_F br_rc = D2D1::RectF(card.left + 22.0f, card.top + 20.0f, card.left + 22.0f + bw, card.top + 42.0f);
    br->SetColor(rgba(244, 108, 138, 0.18f));
    rt->FillRoundedRectangle(D2D1::RoundedRect(br_rc, 11.0f, 11.0f), br.Get());
    br->SetColor(kAccentPink);
    rt->DrawText(badge.c_str(), static_cast<UINT32>(badge.size()), fmt_badge_.Get(), br_rc, br.Get());

    if (current_.audio_muted) {
        const std::wstring mlbl = L"Audio muted";
        D2D1_RECT_F mr_rc = D2D1::RectF(br_rc.right + 8.0f, card.top + 20.0f, br_rc.right + 104.0f, card.top + 42.0f);
        br->SetColor(rgba(164, 206, 255, 0.12f));
        rt->FillRoundedRectangle(D2D1::RoundedRect(mr_rc, 11.0f, 11.0f), br.Get());
        br->SetColor(kTextSecondary);
        rt->DrawText(mlbl.c_str(), static_cast<UINT32>(mlbl.size()), fmt_badge_.Get(), mr_rc, br.Get());
    }

    // Target title & plain reason
    const std::wstring title = PlatformWin::to_wide(current_.target_label.empty() ? "Blocked Window" : current_.target_label);
    br->SetColor(kTextPrimary);
    rt->DrawText(title.c_str(), static_cast<UINT32>(title.size()), fmt_title_.Get(),
                 D2D1::RectF(card.left + 22.0f, card.top + 52.0f, card.right - 22.0f, card.top + 86.0f), br.Get());

    const std::wstring reason = PlatformWin::to_wide(current_.reason);
    br->SetColor(kTextSecondary);
    rt->DrawText(reason.c_str(), static_cast<UINT32>(reason.size()), fmt_body_.Get(),
                 D2D1::RectF(card.left + 22.0f, card.top + 90.0f, card.right - 22.0f, card.top + 144.0f), br.Get());

    // Footer divider
    const float fy = card.bottom - 60.0f;
    br->SetColor(rgba(164, 206, 255, 0.14f));
    rt->DrawLine(D2D1::Point2F(card.left + 18.0f, fy), D2D1::Point2F(card.right - 18.0f, fy), br.Get(), 1.0f);

    // Buttons (KDE HIG trailing alignment: primary + secondary actions grouped cleanly at bottom-right)
    const float by1 = card.bottom - 48.0f;
    const float by2 = card.bottom - 14.0f;
    float rx = card.right - 20.0f;

    btn_rects_[2] = D2D1::RectF(rx - 134.0f, by1, rx, by2);
    rx -= 142.0f;
    if (btn_visible_[1]) {
        btn_rects_[1] = D2D1::RectF(rx - 96.0f, by1, rx, by2);
        rx -= 104.0f;
    } else {
        btn_rects_[1] = D2D1::RectF(0, 0, 0, 0);
    }
    btn_rects_[0] = D2D1::RectF(rx - 144.0f, by1, rx, by2);

    const wchar_t* labels[3] = {L"Return to Focus", L"Appeal…", L"Emergency Exit…"};
    for (int i = 0; i < 3; ++i) {
        if (!btn_visible_[i]) continue;
        const bool primary = (i == 0);
        const bool hov = (hovered_btn_ == i);
        const bool foc = (focused_btn_ == i);
        D2D1_RECT_F r = btn_rects_[i];
        if (primary) {
            br->SetColor(hov ? rgba(74, 152, 238, 0.96f) : rgba(52, 128, 218, 0.92f));
        } else {
            br->SetColor(hov ? rgba(54, 78, 114, 0.85f) : rgba(34, 52, 80, 0.72f));
        }
        rt->FillRoundedRectangle(D2D1::RoundedRect(r, 8.0f, 8.0f), br.Get());
        br->SetColor(foc ? kAccentCyan : (primary ? rgba(164, 218, 255, 0.55f) : rgba(164, 206, 255, 0.24f)));
        rt->DrawRoundedRectangle(inset_rrect(r, 8.0f, foc ? 1.5f : 1.0f), br.Get(), foc ? 1.5f : 1.0f);
        br->SetColor(kTextPrimary);
        rt->DrawText(labels[i], static_cast<UINT32>(wcslen(labels[i])), fmt_btn_.Get(), r, br.Get());
    }

    rt->SetTransform(D2D1::Matrix3x2F::Identity());
}

LRESULT CALLBACK GuardOverlayWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    GuardOverlayWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
        self = static_cast<GuardOverlayWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<GuardOverlayWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->handle_message(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT GuardOverlayWindow::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_TIMER:
        if (wp == kTimerGuardAnimId) step_animation();
        return 0;
    case WM_MOUSEMOVE: {
        if (!tracking_mouse_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
            TrackMouseEvent(&tme);
            tracking_mouse_ = true;
        }
        const float sc = dpi_ / 96.0f;
        const int hit = hit_test_button(static_cast<float>(GET_X_LPARAM(lp)) / sc,
                                        static_cast<float>(GET_Y_LPARAM(lp)) / sc);
        if (hit != hovered_btn_) {
            hovered_btn_ = hit;
            paint_layered();
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        tracking_mouse_ = false;
        if (hovered_btn_ != -1) {
            hovered_btn_ = -1;
            if (visible_) paint_layered();
        }
        return 0;
    case WM_LBUTTONDOWN: {
        const float sc = dpi_ / 96.0f;
        pressed_btn_ = hit_test_button(static_cast<float>(GET_X_LPARAM(lp)) / sc,
                                       static_cast<float>(GET_Y_LPARAM(lp)) / sc);
        hovered_btn_ = pressed_btn_;
        SetCapture(hwnd_);
        paint_layered();
        return 0;
    }
    case WM_LBUTTONUP: {
        if (GetCapture() == hwnd_) ReleaseCapture();
        const float sc = dpi_ / 96.0f;
        const int hit = hit_test_button(static_cast<float>(GET_X_LPARAM(lp)) / sc,
                                        static_cast<float>(GET_Y_LPARAM(lp)) / sc);
        const int pressed = pressed_btn_;
        pressed_btn_ = -1;
        hovered_btn_ = hit;
        if (hit >= 0 && (pressed == -1 || pressed == hit)) {
            if (hit == 0) invoke_action(GuardShieldAction::ReturnToFocus);
            else if (hit == 1) invoke_action(GuardShieldAction::Appeal);
            else if (hit == 2) invoke_action(GuardShieldAction::EmergencyExit);
            return 0;
        }
        if (visible_) paint_layered();
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_RETURN || wp == VK_SPACE) {
            if (focused_btn_ == 0) invoke_action(GuardShieldAction::ReturnToFocus);
            else if (focused_btn_ == 1) invoke_action(GuardShieldAction::Appeal);
            else if (focused_btn_ == 2) invoke_action(GuardShieldAction::EmergencyExit);
            return 0;
        }
        if (wp == VK_ESCAPE) {
            invoke_action(GuardShieldAction::ReturnToFocus);
            return 0;
        }
        if (wp == VK_TAB || wp == VK_LEFT || wp == VK_RIGHT) {
            const bool back = (wp == VK_LEFT) || (wp == VK_TAB && (GetKeyState(VK_SHIFT) & 0x8000) != 0);
            for (int step = 0; step < 3; ++step) {
                focused_btn_ = (focused_btn_ + (back ? 2 : 1)) % 3;
                if (btn_visible_[focused_btn_]) break;
            }
            paint_layered();
            return 0;
        }
        return 0;
    default:
        return DefWindowProcW(hwnd_, msg, wp, lp);
    }
}

} // namespace lucent::win
