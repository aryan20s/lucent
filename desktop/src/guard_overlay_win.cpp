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
    dwrite_ = dwrite;
    d2d_factory_ = d2d_factory;
    on_action_ = std::move(on_action);

    // Title and meta are one line each (ellipsis); the message may take two lines
    fmt_title_ = make_overlay_text_format(dwrite_, 20.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    fmt_meta_ = make_overlay_text_format(dwrite_, 13.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_TRAILING, true);
    fmt_body_ = make_overlay_text_format(dwrite_, 13.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, false);
    if (fmt_body_) fmt_body_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    fmt_btn_ = make_overlay_text_format(dwrite_, 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, true);

    if (d2d_factory_) {
        const D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(
            D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
        d2d_factory_->CreateStrokeStyle(sp, nullptr, 0, &round_stroke_);
        // Hourglass, drawn in a 24-unit box
        if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&hourglass_geo_)) && hourglass_geo_) {
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(hourglass_geo_->Open(&sink)) && sink) {
                const auto line = [&](float x0, float y0, float x1, float y1) {
                    sink->BeginFigure(D2D1::Point2F(x0, y0), D2D1_FIGURE_BEGIN_HOLLOW);
                    sink->AddLine(D2D1::Point2F(x1, y1));
                    sink->EndFigure(D2D1_FIGURE_END_OPEN);
                };
                line(6.0f, 3.0f, 18.0f, 3.0f);
                line(6.0f, 21.0f, 18.0f, 21.0f);
                for (const float dir : {1.0f, -1.0f}) { // upper bulb, then lower bulb
                    const auto y = [dir](float v) { return 12.0f - dir * (12.0f - v); };
                    sink->BeginFigure(D2D1::Point2F(7.0f, y(3.0f)), D2D1_FIGURE_BEGIN_HOLLOW);
                    sink->AddLine(D2D1::Point2F(7.0f, y(5.5f)));
                    sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(7.0f, y(7.7f)), D2D1::Point2F(9.0f, y(9.1f)),
                                                        D2D1::Point2F(12.0f, 12.0f)));
                    sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(15.0f, y(9.1f)), D2D1::Point2F(17.0f, y(7.7f)),
                                                        D2D1::Point2F(17.0f, y(5.5f))));
                    sink->AddLine(D2D1::Point2F(17.0f, y(3.0f)));
                    sink->EndFigure(D2D1_FIGURE_END_OPEN);
                }
                sink->Close();
            }
        }
    }

    if (!create_window(hInstance, L"LucentGuardShieldWin", L"Lucent Guard", WS_EX_TOPMOST | WS_EX_TOOLWINDOW, 10, 10)) {
        return false;
    }
    // Software target: the blurred backdrop bitmap is rebuilt per capture and drawn at full window size
    return create_render_target(d2d_factory, D2D1_RENDER_TARGET_TYPE_SOFTWARE);
}

void GuardOverlayWindow::destroy() {
    destroy_window();
    visible_ = false;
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
    buttons_.reset(/*focus=*/0); // the primary action: "Return to Focus" or "Close <app>"
    layout_card();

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

    refresh_dpi();
    const float sc = dpi_scale();

    const int min_w_px = static_cast<int>(std::ceil((kCardW + 48.0f) * sc));
    const int min_h_px = static_cast<int>(std::ceil((card_h_ + 48.0f) * sc));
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

    pos_ = POINT{target_rc.left, target_rc.top};
    SetWindowPos(hwnd_, HWND_TOPMOST, target_rc.left, target_rc.top, w_px, h_px, SWP_SHOWWINDOW);
    SetForegroundWindow(hwnd_);

    const bool animate = !immediate_anim && system_animations_enabled();
    if (animate) {
        anim_.begin_in();
    } else {
        stop_anim_timer();
        anim_.snap_shown();
    }
    paint_layered();
    if (animate) start_anim_timer();
}

float GuardOverlayWindow::text_width(IDWriteTextFormat* fmt, const std::wstring& s) const {
    if (!dwrite_ || !fmt || s.empty()) return 0.0f;
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite_->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), fmt, 4096.0f, 64.0f, &layout)) || !layout) {
        return static_cast<float>(s.size()) * 7.5f;
    }
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    return std::ceil(m.widthIncludingTrailingWhitespace);
}

float GuardOverlayWindow::text_height(IDWriteTextFormat* fmt, const std::wstring& s, float max_w) const {
    if (!dwrite_ || !fmt || s.empty()) return 0.0f;
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite_->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), fmt, max_w, 400.0f, &layout)) || !layout) {
        return 20.0f;
    }
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    return std::ceil(m.height);
}

void GuardOverlayWindow::layout_card() {
    const GuardPrompt& p = current_.prompt;
    title_w_ = PlatformWin::to_wide(!p.title.empty() ? p.title
                                    : (!current_.target_label.empty() ? current_.target_label : "Blocked window"));
    meta_w_ = PlatformWin::to_wide(p.meta);
    message_w_ = PlatformWin::to_wide(p.message);

    // Message: under the title, beside the icon, at most two lines
    const float text_w = kCardW - kPad * 2.0f - kIcon - 14.0f;
    message_h_ = std::clamp(text_height(fmt_body_.Get(), message_w_, text_w), 18.0f, 40.0f);
    const float header_h = std::max(kIcon, 28.0f + message_h_);
    const bool meter = p.meter_limit_sec > 0;
    card_h_ = kPad + header_h + (meter ? 18.0f + 6.0f : 0.0f) + kPad + kFooterH;

    card_buttons_.clear();
    const auto add = [&](std::wstring label, bool primary, GuardShieldAction act) {
        const float w = std::max(96.0f, text_width(fmt_btn_.Get(), label) + 36.0f);
        card_buttons_.push_back(CardButton{std::move(label), w, primary, act});
    };
    if (p.checkin) {
        // Long names would crowd the footer: "Close" alone says the same
        std::wstring close = L"Close " + title_w_;
        if (text_width(fmt_btn_.Get(), close) > 180.0f) close = L"Close";
        add(std::move(close), true, GuardShieldAction::CheckinClose);
        add(L"Keep Using", false, GuardShieldAction::CheckinKeepUsing);
    } else {
        add(L"Return to Focus", true, GuardShieldAction::ReturnToFocus);
        if (current_.appeal_enabled) add(L"Appeal\u2026", false, GuardShieldAction::Appeal);
        add(L"Emergency Exit\u2026", false, GuardShieldAction::EmergencyExit);
    }
}

void GuardOverlayWindow::bring_to_front() {
    if (!visible_ || !hwnd_) return;
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(hwnd_);
}

void GuardOverlayWindow::dismiss(bool immediate) {
    if (!visible_ || !hwnd_) return;
    visible_ = false;
    if (GetCapture() == hwnd_) ReleaseCapture();
    if (immediate || !system_animations_enabled()) {
        stop_anim_timer();
        anim_.snap_hidden();
        ShowWindow(hwnd_, SW_HIDE);
        return;
    }
    anim_.begin_out();
    start_anim_timer();
}

void GuardOverlayWindow::step_animation() {
    if (anim_.phase() == OverlayAnimator::Phase::Idle) {
        stop_anim_timer();
        return;
    }
    const OverlayAnimator::Step st = anim_.step();
    if (st == OverlayAnimator::Step::Hidden) {
        stop_anim_timer();
        ShowWindow(hwnd_, SW_HIDE);
        return;
    }
    if (st == OverlayAnimator::Step::Shown) stop_anim_timer();
    paint_layered();
}
void GuardOverlayWindow::invoke_action(GuardShieldAction act) {
    GuardShieldEvent ev = current_;
    dismiss();
    if (on_action_) on_action_(ev, act);
}

void GuardOverlayWindow::paint_layered() {
    // Entrance: spring scale-up and drop-in. Exit: shrink slightly and sink while fading.
    float scale = 1.0f, offset_y = 0.0f;
    if (anim_.phase() == OverlayAnimator::Phase::In) {
        const float p = anim_.spring();
        scale = 0.90f + 0.10f * p;
        offset_y = -16.0f * (1.0f - p);
    } else if (anim_.phase() == OverlayAnimator::Phase::Out) {
        const float u = anim_.exit_progress();
        const float t = u * u;
        scale = 1.0f - 0.06f * t;
        offset_y = 10.0f * t;
    }

    const float sc = dpi_scale();
    const int w_px = std::max(1, static_cast<int>(std::round(overlay_w_dip_ * sc)));
    const int h_px = std::max(1, static_cast<int>(std::round(overlay_h_dip_ * sc)));
    present(pos_, w_px, h_px, anim_.opacity(), [&](ID2D1RenderTarget* rt) {
        render_into(rt, overlay_w_dip_, overlay_h_dip_, scale, offset_y);
    });
}
void GuardOverlayWindow::render_into(ID2D1RenderTarget* rt, float w_dip, float h_dip, float scale, float offset_y) {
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
        std::floor(cx - kCardW * 0.5f), std::floor(cy - card_h_ * 0.5f),
        std::floor(cx + kCardW * 0.5f), std::floor(cy - card_h_ * 0.5f) + card_h_);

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

    // Header: icon, then the title with its meta on one line and the message under them
    const D2D1_RECT_F icon_box = D2D1::RectF(card.left + kPad, card.top + kPad, card.left + kPad + kIcon, card.top + kPad + kIcon);
    draw_icon(rt, br.Get(), icon_box);

    const float tl = icon_box.right + 14.0f;
    const float tr = card.right - kPad;
    const float meta_w = meta_w_.empty() ? 0.0f : std::min(160.0f, text_width(fmt_meta_.Get(), meta_w_));
    if (!meta_w_.empty()) {
        br->SetColor(rgba(188, 214, 242, 0.90f));
        rt->DrawText(meta_w_.c_str(), static_cast<UINT32>(meta_w_.size()), fmt_meta_.Get(),
                     D2D1::RectF(tr - meta_w, card.top + kPad + 2.0f, tr, card.top + kPad + 26.0f), br.Get());
    }
    br->SetColor(kTextPrimary);
    rt->DrawText(title_w_.c_str(), static_cast<UINT32>(title_w_.size()), fmt_title_.Get(),
                 D2D1::RectF(tl, card.top + kPad, tr - (meta_w > 0.0f ? meta_w + 12.0f : 0.0f), card.top + kPad + 26.0f), br.Get());
    br->SetColor(kTextSecondary);
    rt->DrawText(message_w_.c_str(), static_cast<UINT32>(message_w_.size()), fmt_body_.Get(),
                 D2D1::RectF(tl, card.top + kPad + 28.0f, tr, card.top + kPad + 28.0f + message_h_), br.Get());

    // Meter under the header, full card width
    if (current_.prompt.meter_limit_sec > 0) {
        const float header_h = std::max(kIcon, 28.0f + message_h_);
        const float my = card.top + kPad + header_h + 18.0f;
        draw_meter(rt, br.Get(), D2D1::RectF(card.left + kPad, my, card.right - kPad, my + 6.0f));
    }

    // Footer divider: edge to edge, like the app's dialog footers
    const float fy = card.bottom - kFooterH;
    br->SetColor(rgba(164, 206, 255, 0.14f));
    rt->DrawLine(D2D1::Point2F(card.left + 1.0f, fy), D2D1::Point2F(card.right - 1.0f, fy), br.Get(), 1.0f);

    // Buttons (KDE HIG trailing alignment, primary first), on the same 22 right edge as the text
    const float by1 = card.bottom - 47.0f;
    const float by2 = card.bottom - 13.0f;
    float total = 0.0f;
    for (const auto& b : card_buttons_) total += b.width;
    total += 8.0f * static_cast<float>(card_buttons_.empty() ? 0 : card_buttons_.size() - 1);
    float bx = card.right - kPad - total;
    // Registration order = keyboard focus order
    for (const auto& b : card_buttons_) {
        const D2D1_RECT_F r = D2D1::RectF(bx, by1, bx + b.width, by2);
        bx += b.width + 8.0f;
        const int i = buttons_.count();
        const bool hov = buttons_.hovered(i);
        const bool foc = buttons_.focused(i);
        if (b.primary) {
            br->SetColor(hov ? rgba(74, 152, 238, 0.96f) : rgba(52, 128, 218, 0.92f));
        } else {
            br->SetColor(hov ? rgba(54, 78, 114, 0.85f) : rgba(34, 52, 80, 0.72f));
        }
        rt->FillRoundedRectangle(D2D1::RoundedRect(r, 8.0f, 8.0f), br.Get());
        br->SetColor(foc ? kAccentCyan : (b.primary ? rgba(164, 218, 255, 0.55f) : rgba(164, 206, 255, 0.24f)));
        rt->DrawRoundedRectangle(inset_rrect(r, 8.0f, foc ? 1.5f : 1.0f), br.Get(), foc ? 1.5f : 1.0f);
        br->SetColor(kTextPrimary);
        rt->DrawText(b.label.c_str(), static_cast<UINT32>(b.label.size()), fmt_btn_.Get(), r, br.Get());
        // Hit rects live in window space, so undo the card's animation transform
        D2D1::Matrix3x2F m;
        rt->GetTransform(&m);
        const D2D1_POINT_2F a = m.TransformPoint(D2D1::Point2F(r.left, r.top));
        const D2D1_POINT_2F c = m.TransformPoint(D2D1::Point2F(r.right, r.bottom));
        const GuardShieldAction action = b.action;
        buttons_.add(D2D1::RectF(a.x, a.y, c.x, c.y), [this, action]() { invoke_action(action); });
    }

    rt->SetTransform(D2D1::Matrix3x2F::Identity());
}

void GuardOverlayWindow::draw_icon(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, D2D1_RECT_F box) {
    const bool checkin = current_.prompt.checkin;
    br->SetColor(checkin ? rgba(255, 210, 122, 0.12f) : rgba(244, 108, 138, 0.14f));
    rt->FillRoundedRectangle(D2D1::RoundedRect(box, 10.0f, 10.0f), br);

    // 22 DIP glyph from a 24-unit drawing, centred in the box
    D2D1::Matrix3x2F base;
    rt->GetTransform(&base);
    constexpr float kGlyph = 22.0f;
    const float s = kGlyph / 24.0f;
    const float ox = box.left + (box.right - box.left - kGlyph) * 0.5f;
    const float oy = box.top + (box.bottom - box.top - kGlyph) * 0.5f;
    rt->SetTransform(D2D1::Matrix3x2F::Scale(s, s) * D2D1::Matrix3x2F::Translation(ox, oy) * base);
    br->SetColor(checkin ? kAccentAmber : kAccentPink);
    if (checkin && hourglass_geo_) {
        rt->DrawGeometry(hourglass_geo_.Get(), br, 1.8f, round_stroke_.Get());
    } else {
        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(12.0f, 12.0f), 8.5f, 8.5f), br, 1.8f, round_stroke_.Get());
        rt->DrawLine(D2D1::Point2F(6.0f, 6.0f), D2D1::Point2F(18.0f, 18.0f), br, 1.8f, round_stroke_.Get());
    }
    rt->SetTransform(base);
}

void GuardOverlayWindow::draw_meter(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, D2D1_RECT_F bar) {
    const GuardPrompt& p = current_.prompt;
    const int64_t limit = std::max<int64_t>(1, p.meter_limit_sec);
    const int64_t used = std::clamp<int64_t>(p.meter_used_sec, 0, limit);
    // One segment per check-in interval; a single bar when there are none (or too many to read)
    int64_t step = p.meter_step_sec > 0 ? p.meter_step_sec : limit;
    if ((limit + step - 1) / step > 24) step = limit;
    const int n = static_cast<int>((limit + step - 1) / step);
    constexpr float kGap = 4.0f;
    const float span = (bar.right - bar.left) - kGap * static_cast<float>(n - 1);
    const D2D1_COLOR_F on = p.checkin ? kAccentAmber : kAccentPink;
    float x = bar.left;
    for (int i = 0; i < n; ++i) {
        const int64_t s0 = static_cast<int64_t>(i) * step;
        const int64_t s1 = std::min(limit, s0 + step);
        const float w = span * static_cast<float>(s1 - s0) / static_cast<float>(limit);
        const D2D1_RECT_F seg = D2D1::RectF(x, bar.top, x + w, bar.bottom);
        br->SetColor(rgba(255, 255, 255, 0.09f));
        rt->FillRoundedRectangle(D2D1::RoundedRect(seg, 3.0f, 3.0f), br);
        const float fill = std::clamp(static_cast<float>(used - s0) / static_cast<float>(s1 - s0), 0.0f, 1.0f);
        if (fill > 0.0f) {
            br->SetColor(on);
            rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(seg.left, seg.top, seg.left + w * fill, seg.bottom), 3.0f, 3.0f), br);
        }
        x += w + kGap;
    }
}

LRESULT GuardOverlayWindow::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_TIMER:
        if (is_anim_timer(wp)) step_animation();
        return 0;
    case WM_MOUSEMOVE:
    case WM_MOUSELEAVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
        route_pointer(msg, lp, visible_);
        return 0;
    case WM_KEYDOWN:
        if (!visible_) return 0;
        if (wp == VK_ESCAPE) {
            invoke_action(current_.prompt.checkin ? GuardShieldAction::CheckinKeepUsing : GuardShieldAction::ReturnToFocus);
            return 0;
        }
        route_button_key(wp);
        return 0;
    default:
        return DefWindowProcW(hwnd_, msg, wp, lp);
    }
}

} // namespace lucent::win