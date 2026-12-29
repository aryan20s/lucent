#include "layered_overlay_win.hpp"
#include "qa_capture_win.hpp"
#include "theme.hpp"

#include <windowsx.h>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace lucent::win {

namespace {

constexpr float kTwoPi = 6.283185307f;
constexpr float kMaxFrameDt = 0.05f;  // longer stalls are treated as one 50 ms frame
constexpr float kSubstep = 0.004f;    // spring integration step, independent of timer rate

int64_t qpc_now() noexcept {
    return std::chrono::steady_clock::now().time_since_epoch().count();
}

int64_t qpc_freq() noexcept {
    using P = std::chrono::steady_clock::period;
    return static_cast<int64_t>(P::den / P::num);
}

} // namespace

bool system_animations_enabled() noexcept {
    BOOL enabled = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) return enabled != FALSE;
    return true;
}

// --- OverlayAnimator -----------------------------------------------------------------------

void OverlayAnimator::mark_time() noexcept {
    t_ = 0.0f;
    last_qpc_ = qpc_now();
}

void OverlayAnimator::begin_in() noexcept {
    phase_ = Phase::In;
    p_ = 0.0f;
    v_ = 0.0f;
    opacity_ = 0.0f;
    mark_time();
}

void OverlayAnimator::begin_out() noexcept {
    if (phase_ == Phase::Out) return;
    phase_ = Phase::Out;
    mark_time();
}

void OverlayAnimator::snap_shown() noexcept {
    phase_ = Phase::Idle;
    p_ = 1.0f;
    v_ = 0.0f;
    t_ = 1.0f;
    opacity_ = 1.0f;
}

void OverlayAnimator::snap_hidden() noexcept {
    phase_ = Phase::Idle;
    p_ = 0.0f;
    v_ = 0.0f;
    opacity_ = 0.0f;
}

float OverlayAnimator::exit_progress() const noexcept {
    return phase_ == Phase::Out ? std::clamp(t_ / kExit, 0.0f, 1.0f) : 0.0f;
}

OverlayAnimator::Step OverlayAnimator::step() noexcept {
    if (phase_ == Phase::Idle) return Step::Running;

    const int64_t now = qpc_now();
    const float dt = std::clamp(static_cast<float>(now - last_qpc_) / static_cast<float>(qpc_freq()), 0.001f, kMaxFrameDt);
    last_qpc_ = now;
    t_ += dt;

    if (phase_ == Phase::In) {
        const float omega = kTwoPi / kResponse;
        const float k = omega * omega;
        const float c = 2.0f * kDamping * omega;
        const int steps = std::max(1, static_cast<int>(std::ceil(dt / kSubstep)));
        const float h = dt / static_cast<float>(steps);
        for (int i = 0; i < steps; ++i) {
            const float acc = -k * (p_ - 1.0f) - c * v_;
            v_ += acc * h;
            p_ += v_ * h;
        }
        const float fu = std::min(1.0f, t_ / kFadeIn);
        opacity_ = 1.0f - (1.0f - fu) * (1.0f - fu) * (1.0f - fu);
        if (std::abs(p_ - 1.0f) < 0.0008f && std::abs(v_) < 0.004f && fu >= 1.0f) {
            snap_shown();
            return Step::Shown;
        }
        return Step::Running;
    }

    const float u = std::min(1.0f, t_ / kExit);
    opacity_ = std::max(0.0f, 1.0f - std::pow(u, 1.6f));
    if (u >= 1.0f) {
        snap_hidden();
        return Step::Hidden;
    }
    return Step::Running;
}

// --- OverlayButtons ------------------------------------------------------------------------

std::vector<D2D1_RECT_F> OverlayButtons::rects() const {
    std::vector<D2D1_RECT_F> out;
    out.reserve(items_.size());
    for (const auto& b : items_) out.push_back(b.rect);
    return out;
}

int OverlayButtons::hit(float x, float y) const noexcept {
    for (int i = count() - 1; i >= 0; --i) {
        const D2D1_RECT_F& r = items_[static_cast<size_t>(i)].rect;
        if (x >= r.left && x <= r.right && y >= r.top && y <= r.bottom) return i;
    }
    return -1;
}

bool OverlayButtons::set_hover(int idx) noexcept {
    if (idx == hover_) return false;
    hover_ = idx;
    return true;
}

bool OverlayButtons::invoke(int idx) {
    if (idx < 0 || idx >= count()) return false;
    // Copy first: the callback may hide the overlay, which can rebuild items_
    auto cb = items_[static_cast<size_t>(idx)].click;
    if (!cb) return false;
    cb();
    return true;
}

bool OverlayButtons::release(int idx) {
    const int was_pressed = pressed_;
    pressed_ = -1;
    hover_ = idx;
    if (idx >= 0 && (was_pressed == -1 || was_pressed == idx)) return invoke(idx);
    return false;
}

void OverlayButtons::cycle_focus(bool backwards) noexcept {
    const int n = count();
    if (n == 0) return;
    focus_ = ((focus_ + (backwards ? n - 1 : 1)) % n + n) % n;
}

bool OverlayButtons::activate_focused() {
    return invoke(focus_);
}

// --- LayeredOverlay ------------------------------------------------------------------------

bool LayeredOverlay::create_window(HINSTANCE hInstance, const wchar_t* class_name, const wchar_t* title,
                                   DWORD ex_style, int w_px, int h_px) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &LayeredOverlay::wnd_proc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = class_name;
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(ex_style | WS_EX_LAYERED, class_name, title, WS_POPUP,
                            0, 0, w_px, h_px, nullptr, nullptr, hInstance, this);
    if (!hwnd_) return false;
    refresh_dpi();
    return true;
}

bool LayeredOverlay::create_render_target(ID2D1Factory* d2d, D2D1_RENDER_TARGET_TYPE type) {
    if (!d2d) return false;
    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        type, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi_, dpi_);
    if (FAILED(d2d->CreateDCRenderTarget(&props, dc_rt_.ReleaseAndGetAddressOf()))) return false;
    dc_rt_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    dc_rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    return SUCCEEDED(dc_rt_->CreateSolidColorBrush(lucent::ui::theme::kTextPrimary, brush_.ReleaseAndGetAddressOf()));
}

void LayeredOverlay::destroy_window() {
    stop_anim_timer();
    brush_.Reset();
    dc_rt_.Reset();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    anim_.snap_hidden();
}

bool LayeredOverlay::behind_normal_window() const noexcept {
    // Bounded: other programs can reorder windows during the walk
    HWND above = GetWindow(hwnd_, GW_HWNDPREV);
    for (int i = 0; above && i < 1024; ++i, above = GetWindow(above, GW_HWNDPREV)) {
        if (IsWindowVisible(above) && !(GetWindowLongPtrW(above, GWL_EXSTYLE) & WS_EX_TOPMOST)) return true;
    }
    return false;
}

void LayeredOverlay::raise() noexcept {
    if (!hwnd_) return;
    constexpr UINT kFlags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
    // A stale topmost style is cleared first, so that setting it again is a real change
    if (behind_normal_window()) SetWindowPos(hwnd_, HWND_NOTOPMOST, 0, 0, 0, 0, kFlags);
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, kFlags);
}

void LayeredOverlay::refresh_dpi() {
    UINT d = hwnd_ ? GetDpiForWindow(hwnd_) : 0;
    if (d < 96) d = GetDpiForSystem();
    dpi_ = static_cast<float>(std::max<UINT>(96, d));
}

void LayeredOverlay::present(POINT pos, int w_px, int h_px, float opacity,
                             const std::function<void(ID2D1RenderTarget*)>& draw) {
    if (!hwnd_ || !dc_rt_ || w_px <= 0 || h_px <= 0) return;

    HDC hdc_screen = GetDC(nullptr);
    HDC hdc_mem = CreateCompatibleDC(hdc_screen);

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w_px;
    bi.bmiHeader.biHeight = -h_px; // top-down premultiplied BGRA
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP hbm = CreateDIBSection(hdc_mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (hbm) {
        HGDIOBJ old = SelectObject(hdc_mem, hbm);
        const RECT bind_rc{0, 0, w_px, h_px};
        dc_rt_->SetDpi(dpi_, dpi_);
        if (SUCCEEDED(dc_rt_->BindDC(hdc_mem, &bind_rc))) {
            buttons_.clear();
            dc_rt_->BeginDraw();
            dc_rt_->SetTransform(D2D1::Matrix3x2F::Identity());
            dc_rt_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
            draw(dc_rt_.Get());
            dc_rt_->SetTransform(D2D1::Matrix3x2F::Identity());
            dc_rt_->EndDraw();
            if (capture_frames_ && bits) {
                GdiFlush();
                const auto* px = static_cast<const uint8_t*>(bits);
                last_frame_.assign(px, px + static_cast<size_t>(w_px) * static_cast<size_t>(h_px) * 4);
                last_w_ = w_px;
                last_h_ = h_px;
            }

            POINT src{0, 0};
            SIZE sz{w_px, h_px};
            BLENDFUNCTION bf{};
            bf.BlendOp = AC_SRC_OVER;
            bf.SourceConstantAlpha = static_cast<BYTE>(std::clamp(static_cast<int>(std::lround(opacity * 255.0f)), 0, 255));
            bf.AlphaFormat = AC_SRC_ALPHA;
            UpdateLayeredWindow(hwnd_, hdc_screen, &pos, &sz, hdc_mem, &src, 0, &bf, ULW_ALPHA);
        }
        SelectObject(hdc_mem, old);
        DeleteObject(hbm);
    }
    DeleteDC(hdc_mem);
    ReleaseDC(nullptr, hdc_screen);
}

bool LayeredOverlay::save_last_frame_bmp(const std::wstring& path, RECT crop_px) const {
    if (last_frame_.empty()) return false;
    return write_bmp24(path, last_frame_.data(), last_w_, last_h_, last_w_ * 4, crop_px);
}

void LayeredOverlay::start_anim_timer() {
    if (hwnd_ && !anim_timer_on_) {
        SetTimer(hwnd_, kAnimTimerId, 8, nullptr);
        anim_timer_on_ = true;
    }
}

void LayeredOverlay::stop_anim_timer() {
    if (hwnd_ && anim_timer_on_) {
        KillTimer(hwnd_, kAnimTimerId);
    }
    anim_timer_on_ = false;
}

bool LayeredOverlay::route_pointer(UINT msg, LPARAM lp, bool interactive) {
    const float x = px_to_dip(GET_X_LPARAM(lp));
    const float y = px_to_dip(GET_Y_LPARAM(lp));
    switch (msg) {
    case WM_MOUSEMOVE:
        if (!interactive) return true;
        if (!tracking_mouse_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
            TrackMouseEvent(&tme);
            tracking_mouse_ = true;
        }
        if (buttons_.set_hover(buttons_.hit(x, y))) repaint();
        return true;
    case WM_MOUSELEAVE:
        tracking_mouse_ = false;
        if (buttons_.set_hover(-1) && interactive) repaint();
        return true;
    case WM_LBUTTONDOWN:
        if (!interactive) return true;
        buttons_.press(buttons_.hit(x, y));
        SetCapture(hwnd_);
        repaint();
        return true;
    case WM_LBUTTONUP:
        if (GetCapture() == hwnd_) ReleaseCapture();
        if (!interactive) return true;
        if (!buttons_.release(buttons_.hit(x, y))) repaint();
        return true;
    default:
        return false;
    }
}

bool LayeredOverlay::route_button_key(WPARAM vk) {
    if (vk == VK_TAB || vk == VK_LEFT || vk == VK_RIGHT) {
        const bool back = (vk == VK_LEFT) || (vk == VK_TAB && (GetKeyState(VK_SHIFT) & 0x8000) != 0);
        buttons_.cycle_focus(back);
        repaint();
        return true;
    }
    if (vk == VK_RETURN || vk == VK_SPACE) {
        return buttons_.activate_focused();
    }
    return false;
}

LRESULT CALLBACK LayeredOverlay::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    LayeredOverlay* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
        self = static_cast<LayeredOverlay*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<LayeredOverlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (msg == WM_NCDESTROY && self) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    return self ? self->handle_message(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

float overlay_cap(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const std::wstring& s, float l, float y, float r,
                  IDWriteTextFormat* fmt, D2D1_COLOR_F col) {
    using namespace lucent::ui::theme;
    const float size = fmt->GetFontSize(), base = y + std::round(size * 0.7f), top = base - size * kAscent;
    if (!s.empty() && r > l) {
        br->SetColor(col);
        rt->DrawTextW(s.c_str(), static_cast<UINT32>(s.size()), fmt, D2D1::RectF(l, top, r, top + size * kLineBox), br);
    }
    return base;
}

float overlay_text_w(IDWriteFactory* dwrite, IDWriteTextFormat* fmt, const std::wstring& s) {
    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    DWRITE_TEXT_METRICS m{};
    if (!dwrite || !fmt || s.empty()) return 0.0f;
    if (FAILED(dwrite->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), fmt, 4096.0f, 64.0f, layout.GetAddressOf())) || FAILED(layout->GetMetrics(&m))) {
        return static_cast<float>(s.size()) * 7.5f;
    }
    return std::ceil(m.widthIncludingTrailingWhitespace);
}

Microsoft::WRL::ComPtr<IDWriteTextFormat> make_overlay_text_format(
    IDWriteFactory* dwrite, float size, DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT align, bool single_line) {
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt;
    if (!dwrite || FAILED(dwrite->CreateTextFormat(lucent::ui::theme::kPrimaryFont, nullptr, weight,
                                                   DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                   size, L"en-US", fmt.GetAddressOf()))) {
        return nullptr;
    }
    fmt->SetTextAlignment(align);
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (single_line) {
        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        Microsoft::WRL::ComPtr<IDWriteInlineObject> ellipsis;
        dwrite->CreateEllipsisTrimmingSign(fmt.Get(), ellipsis.GetAddressOf());
        fmt->SetTrimming(&trim, ellipsis.Get());
    } else {
        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    }
    return fmt;
}

} // namespace lucent::win
