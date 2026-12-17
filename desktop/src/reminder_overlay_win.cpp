#include "reminder_overlay_win.hpp"
#include "platform_win.hpp"
#include "theme.hpp"

#include <windowsx.h>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace lucent::win {

using namespace lucent::ui::theme;

namespace {

constexpr UINT_PTR kTimerTopmostId        = 101;
constexpr UINT_PTR kTimerFsBreakthroughId = 102;
constexpr UINT_PTR kTimerAnimId           = 103;

constexpr float kOverlayDipW = 544.0f;
constexpr float kCanvasPad   = 24.0f; // Transparent margin for unclipped spring overshoot + drop

// macOS Crisp Alert physics
constexpr float kSpringResponse = 0.34f;
constexpr float kSpringDamping  = 0.76f;
constexpr float kFadeInDur      = 0.14f;
constexpr float kExitDur        = 0.18f;
constexpr float kTwoPi          = 6.283185307f;

bool pt_in(float x, float y, D2D1_RECT_F r) noexcept {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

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

bool ReminderOverlayWindow::animations_enabled() const noexcept {
    BOOL enabled = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) {
        return enabled != FALSE;
    }
    return true;
}

float ReminderOverlayWindow::compute_panel_height_dip() const noexcept {
    const bool has_step = !current_.tiny_action.empty();
    const bool has_link = !current_.launch_target.empty();
    if (has_step && has_link) return 266.0f;
    if (has_step || has_link) return 234.0f;
    return 178.0f;
}

D2D1_RECT_F ReminderOverlayWindow::panel_rect_dip() const noexcept {
    return D2D1::RectF(kCanvasPad, kCanvasPad, kCanvasPad + kOverlayDipW, kCanvasPad + panel_h_dip_);
}

std::vector<D2D1_RECT_F> ReminderOverlayWindow::button_rects_dip() const {
    std::vector<D2D1_RECT_F> out;
    out.reserve(buttons_.size());
    for (const auto& b : buttons_) out.push_back(b.rect);
    return out;
}

bool ReminderOverlayWindow::create(
    HINSTANCE hInstance, ID2D1Factory* d2d, IDWriteFactory* dwrite, AudioPlayer* audio, ActionCallback on_action) {
    d2d_ = d2d;
    dwrite_ = dwrite;
    audio_ = audio;
    on_action_ = std::move(on_action);

    LARGE_INTEGER fq{};
    QueryPerformanceFrequency(&fq);
    qpc_freq_ = std::max<int64_t>(1, fq.QuadPart);

    auto make_fmt = [&](Microsoft::WRL::ComPtr<IDWriteTextFormat>& out, const wchar_t* fam,
                        DWRITE_FONT_WEIGHT w, float sz,
                        DWRITE_TEXT_ALIGNMENT ha = DWRITE_TEXT_ALIGNMENT_LEADING) -> bool {
        if (FAILED(dwrite_->CreateTextFormat(fam, nullptr, w, DWRITE_FONT_STYLE_NORMAL,
                                             DWRITE_FONT_STRETCH_NORMAL, sz, L"en-US", out.GetAddressOf()))) return false;
        out->SetTextAlignment(ha);
        out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        Microsoft::WRL::ComPtr<IDWriteInlineObject> ellipsis;
        dwrite_->CreateEllipsisTrimmingSign(out.Get(), ellipsis.GetAddressOf());
        out->SetTrimming(&trim, ellipsis.Get());
        return true;
    };

    if (!make_fmt(fmt_h1_, kPrimaryFont, DWRITE_FONT_WEIGHT_SEMI_BOLD, 21.0f)) return false;
    if (!make_fmt(fmt_body_, kPrimaryFont, DWRITE_FONT_WEIGHT_NORMAL, 13.5f)) return false;
    if (!make_fmt(fmt_small_center_, kPrimaryFont, DWRITE_FONT_WEIGHT_SEMI_BOLD, 12.0f, DWRITE_TEXT_ALIGNMENT_CENTER)) return false;
    if (!make_fmt(fmt_mono_, kPrimaryFont, DWRITE_FONT_WEIGHT_SEMI_BOLD, 12.0f)) return false;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &ReminderOverlayWindow::wnd_proc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"LucentUndismissableReminder";
    RegisterClassExW(&wc);

    dpi_ = static_cast<float>(GetDpiForSystem());
    if (dpi_ < 96.0f) dpi_ = 96.0f;
    panel_h_dip_ = 266.0f;
    const float scale = dpi_ / 96.0f;
    px_w_ = static_cast<int>(std::round((kOverlayDipW + kCanvasPad * 2.0f) * scale));
    px_h_ = static_cast<int>(std::round((panel_h_dip_ + kCanvasPad * 2.0f) * scale));

    hwnd_ = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        wc.lpszClassName,
        L"Reminder",
        WS_POPUP,
        0, 0, px_w_, px_h_,
        nullptr, nullptr, hInstance, this);
    if (!hwnd_) return false;

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        dpi_, dpi_);
    if (FAILED(d2d_->CreateDCRenderTarget(&props, dc_rt_.GetAddressOf()))) return false;
    dc_rt_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    dc_rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    if (FAILED(dc_rt_->CreateSolidColorBrush(kTextPrimary, brush_.GetAddressOf()))) return false;

    start_watchdog();
    return true;
}

void ReminderOverlayWindow::destroy() {
    stop_watchdog();
    if (hwnd_) {
        KillTimer(hwnd_, kTimerTopmostId);
        KillTimer(hwnd_, kTimerFsBreakthroughId);
        KillTimer(hwnd_, kTimerAnimId);
    }
    brush_.Reset();
    dc_rt_.Reset();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void ReminderOverlayWindow::refresh_dpi_and_metrics() {
    if (!hwnd_) return;
    UINT d = GetDpiForWindow(hwnd_);
    if (d < 96) d = GetDpiForSystem();
    if (d < 96) d = 96;
    dpi_ = static_cast<float>(d);
    panel_h_dip_ = compute_panel_height_dip();
    const float scale = dpi_ / 96.0f;
    px_w_ = static_cast<int>(std::round((kOverlayDipW + kCanvasPad * 2.0f) * scale));
    px_h_ = static_cast<int>(std::round((panel_h_dip_ + kCanvasPad * 2.0f) * scale));
    if (dc_rt_) {
        dc_rt_->SetDpi(dpi_, dpi_);
    }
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
    hover_idx_ = -1;
    pressed_idx_ = -1;
    focus_idx_ = 1;
    mouse_x_dip_ = -1.0f;
    mouse_y_dip_ = -1.0f;
    last_heartbeat_ms_.store(GetTickCount64());

    if (audio_) {
        audio_->play_async(current_.pad);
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

    const bool animate = !immediate_anim && animations_enabled();
    if (animate) {
        anim_phase_ = AnimPhase::In;
        anim_t_ = 0.0f;
        anim_p_ = 0.0f;
        anim_v_ = 0.0f;
        anim_opacity_ = 0.0f;
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        last_qpc_ = now.QuadPart;
    } else {
        KillTimer(hwnd_, kTimerAnimId);
        anim_phase_ = AnimPhase::Idle;
        anim_p_ = 1.0f;
        anim_v_ = 0.0f;
        anim_t_ = 1.0f;
        anim_opacity_ = 1.0f;
    }

    render_layered();
    SetWindowPos(hwnd_, HWND_TOPMOST, pos_.x, pos_.y, px_w_, px_h_, SWP_SHOWWINDOW);
    ShowWindow(hwnd_, SW_SHOWNORMAL);
    window_shown_ = true;
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);
    SetTimer(hwnd_, kTimerTopmostId, 500, nullptr);
    if (animate) {
        SetTimer(hwnd_, kTimerAnimId, 10, nullptr);
    }
}

void ReminderOverlayWindow::hide_reminder(bool immediate) {
    if (!hwnd_) return;
    visible_ = false;
    pending_fs_breakthrough_ = false;
    hover_idx_ = -1;
    pressed_idx_ = -1;
    if (GetCapture() == hwnd_) ReleaseCapture();
    KillTimer(hwnd_, kTimerTopmostId);
    KillTimer(hwnd_, kTimerFsBreakthroughId);

    if (!window_shown_) {
        KillTimer(hwnd_, kTimerAnimId);
        anim_phase_ = AnimPhase::Idle;
        return;
    }

    const bool animate = !immediate && animations_enabled();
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

void ReminderOverlayWindow::step_animation() {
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

int ReminderOverlayWindow::hit_test_dip(float x_dip, float y_dip) const noexcept {
    for (int i = static_cast<int>(buttons_.size()) - 1; i >= 0; --i) {
        if (pt_in(x_dip, y_dip, buttons_[static_cast<size_t>(i)].rect)) return i;
    }
    return -1;
}

LRESULT CALLBACK ReminderOverlayWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    ReminderOverlayWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
        self = static_cast<ReminderOverlayWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<ReminderOverlayWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->handle_message(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT ReminderOverlayWindow::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SYSCOMMAND:
        // Block Alt+F4 / system close so the reminder cannot be silently dismissed
        if ((wp & 0xFFF0) == SC_CLOSE) return 0;
        return DefWindowProcW(hwnd_, msg, wp, lp);
    case WM_CLOSE:
        return 0;
    case WM_DPICHANGED: {
        refresh_dpi_and_metrics();
        if (window_shown_) render_layered();
        return 0;
    }
    case WM_KEYDOWN:
        if (!visible_) return 0;
        if ((wp == VK_TAB || wp == VK_LEFT || wp == VK_RIGHT) && !buttons_.empty()) {
            const bool back = (wp == VK_LEFT) || (wp == VK_TAB && (GetKeyState(VK_SHIFT) & 0x8000) != 0);
            const int n = static_cast<int>(buttons_.size());
            focus_idx_ = (focus_idx_ + (back ? (n - 1) : 1)) % n;
            render_layered();
            return 0;
        }
        if (wp == VK_RETURN || wp == VK_SPACE) {
            if (focus_idx_ >= 0 && static_cast<size_t>(focus_idx_) < buttons_.size() && buttons_[static_cast<size_t>(focus_idx_)].click) {
                auto cb = buttons_[static_cast<size_t>(focus_idx_)].click;
                cb();
            } else {
                auto ev = current_;
                hide_reminder();
                if (on_action_) on_action_(ev, ReminderAction::StartAndLaunch);
            }
            return 0;
        }
        return 0;
    case WM_TIMER:
        if (wp == kTimerAnimId) {
            step_animation();
            return 0;
        }
        if (wp == kTimerFsBreakthroughId && pending_fs_breakthrough_) {
            PlatformWin::breakthrough_exclusive_fullscreen();
            present_now(false);
            return 0;
        }
        if (wp == kTimerTopmostId && visible_) {
            last_heartbeat_ms_.store(GetTickCount64());
            SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            const uint64_t now = GetTickCount64();
            if (audio_ && (now - last_pad_ms_) >= 8500ULL) {
                audio_->play_async(current_.pad);
                last_pad_ms_ = now;
            }
            return 0;
        }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            return TRUE;
        }
        return DefWindowProcW(hwnd_, msg, wp, lp);
    case WM_MOUSEMOVE: {
        if (!visible_) return 0;
        if (!tracking_mouse_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
            TrackMouseEvent(&tme);
            tracking_mouse_ = true;
        }
        const float inv = 96.0f / std::max(96.0f, dpi_);
        mouse_x_dip_ = static_cast<float>(GET_X_LPARAM(lp)) * inv;
        mouse_y_dip_ = static_cast<float>(GET_Y_LPARAM(lp)) * inv;
        const int nh = hit_test_dip(mouse_x_dip_, mouse_y_dip_);
        if (nh != hover_idx_) {
            hover_idx_ = nh;
            render_layered();
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        tracking_mouse_ = false;
        mouse_x_dip_ = -1.0f;
        mouse_y_dip_ = -1.0f;
        if (hover_idx_ != -1) {
            hover_idx_ = -1;
            if (visible_) render_layered();
        }
        return 0;
    case WM_LBUTTONDOWN: {
        if (!visible_) return 0;
        const float inv = 96.0f / std::max(96.0f, dpi_);
        mouse_x_dip_ = static_cast<float>(GET_X_LPARAM(lp)) * inv;
        mouse_y_dip_ = static_cast<float>(GET_Y_LPARAM(lp)) * inv;
        pressed_idx_ = hit_test_dip(mouse_x_dip_, mouse_y_dip_);
        hover_idx_ = pressed_idx_;
        SetCapture(hwnd_);
        render_layered();
        return 0;
    }
    case WM_LBUTTONUP: {
        if (GetCapture() == hwnd_) ReleaseCapture();
        if (!visible_) return 0;
        const float inv = 96.0f / std::max(96.0f, dpi_);
        const float x_dip = static_cast<float>(GET_X_LPARAM(lp)) * inv;
        const float y_dip = static_cast<float>(GET_Y_LPARAM(lp)) * inv;
        const int hit = hit_test_dip(x_dip, y_dip);
        const int pressed = pressed_idx_;
        pressed_idx_ = -1;
        hover_idx_ = hit;

        if (hit >= 0 && (pressed == -1 || pressed == hit) && static_cast<size_t>(hit) < buttons_.size()) {
            auto cb = buttons_[static_cast<size_t>(hit)].click;
            if (cb) cb();
            return 0;
        }
        render_layered();
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    default:
        return DefWindowProcW(hwnd_, msg, wp, lp);
    }
}

void ReminderOverlayWindow::draw_btn(int idx, D2D1_RECT_F r, const std::wstring& label, int style, std::function<void()> on_click) {
    const bool hov = (hover_idx_ == idx);
    const bool down = (pressed_idx_ == idx && hov);
    const bool foc = (focus_idx_ == idx);

    D2D1_COLOR_F top = hov ? rgba(214, 238, 255, 0.22f) : kGlassBtnTop;
    D2D1_COLOR_F bot = hov ? rgba(130, 184, 242, 0.14f) : kGlassBtnBottom;
    D2D1_COLOR_F rim = foc ? kFocusRing : (hov ? rgba(210, 238, 255, 0.56f) : kGlassBtnBorder);

    if (style == 1) {
        top = down ? rgba(48, 128, 224, 0.85f) : (hov ? rgba(108, 192, 255, 0.84f) : kJewelTop);
        bot = kJewelBottom;
        rim = foc ? kFocusRing : (hov ? rgba(190, 228, 255, 0.72f) : kJewelRim);
    }

    D2D1_GRADIENT_STOP stops[2] = {{0.0f, top}, {1.0f, bot}};
    Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> coll;
    if (SUCCEEDED(dc_rt_->CreateGradientStopCollection(stops, 2, coll.GetAddressOf()))) {
        Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> grad;
        if (SUCCEEDED(dc_rt_->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, r.top), D2D1::Point2F(0, r.bottom)),
                coll.Get(), grad.GetAddressOf()))) {
            dc_rt_->FillRoundedRectangle(D2D1::RoundedRect(r, kCornerRadius, kCornerRadius), grad.Get());
        }
    }
    const float sw = foc ? 1.5f : 1.0f;
    brush_->SetColor(rim);
    dc_rt_->DrawRoundedRectangle(inset_rrect(r, kCornerRadius, sw), brush_.Get(), sw);
    brush_->SetColor(kTextPrimary);
    dc_rt_->DrawTextW(label.c_str(), static_cast<UINT32>(label.size()), fmt_small_center_.Get(), r, brush_.Get());
    buttons_.push_back(Btn{r, std::move(on_click)});
}

void ReminderOverlayWindow::render_layered() {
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
        buttons_.clear();
        const D2D1_RECT_F pr = panel_rect_dip();
        const float rad = 16.0f;
        const D2D1_ROUNDED_RECT outer = D2D1::RoundedRect(pr, rad, rad);

        // macOS Crisp Alert transform: Scale Pop + Drop (entrance) / Dissolve Shrink (exit), center origin
        float ty = 0.0f, sc = 1.0f;
        if (anim_phase_ == AnimPhase::In) {
            const float inv = 1.0f - anim_p_;
            sc = 0.84f + 0.16f * anim_p_;
            ty = -14.0f * inv;
        } else if (anim_phase_ == AnimPhase::Out) {
            const float u = std::clamp(anim_t_ / kExitDur, 0.0f, 1.0f);
            const float ease_in = u * u * (2.2f - 1.2f * u);
            sc = 1.0f - 0.14f * ease_in;
        }

        const D2D1_POINT_2F center = D2D1::Point2F((pr.left + pr.right) * 0.5f, (pr.top + pr.bottom) * 0.5f);
        const D2D1::Matrix3x2F xform =
            D2D1::Matrix3x2F::Scale(sc, sc, center) *
            D2D1::Matrix3x2F::Translation(0.0f, ty);

        dc_rt_->BeginDraw();
        dc_rt_->SetTransform(D2D1::Matrix3x2F::Identity());
        dc_rt_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        dc_rt_->SetTransform(xform);

        // Frosted dark sapphire crystal panel
        {
            D2D1_GRADIENT_STOP stops[2] = {{0.0f, rgba(22, 44, 78, 0.97f)}, {1.0f, rgba(9, 18, 36, 0.98f)}};
            Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> coll;
            Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> bg;
            if (SUCCEEDED(dc_rt_->CreateGradientStopCollection(stops, 2, coll.GetAddressOf())) &&
                SUCCEEDED(dc_rt_->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, pr.top), D2D1::Point2F(0, pr.bottom)),
                    coll.Get(), bg.GetAddressOf()))) {
                dc_rt_->FillRoundedRectangle(outer, bg.Get());
            }
        }
        // Smooth top-lit glass rim
        {
            D2D1_GRADIENT_STOP stops[3] = {
                {0.00f, rgba(224, 244, 255, 0.44f)},
                {0.52f, rgba(196, 230, 255, 0.30f)},
                {1.00f, rgba(182, 224, 255, 0.24f)}
            };
            Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> coll;
            Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> rim;
            if (SUCCEEDED(dc_rt_->CreateGradientStopCollection(stops, 3, coll.GetAddressOf())) &&
                SUCCEEDED(dc_rt_->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, pr.top), D2D1::Point2F(0, pr.top + 24.0f)),
                    coll.Get(), rim.GetAddressOf()))) {
                dc_rt_->DrawRoundedRectangle(inset_rrect(pr, rad, 1.25f), rim.Get(), 1.25f);
            } else {
                brush_->SetColor(rgba(182, 224, 255, 0.34f));
                dc_rt_->DrawRoundedRectangle(inset_rrect(pr, rad, 1.25f), brush_.Get(), 1.25f);
            }
        }

        const float l = pr.left + 22.0f;
        const float r = pr.right - 22.0f;

        // Clean header: Strictness badge + plain timing context (no "Reminder ·" or separator chains)
        const std::wstring badge = strictness_badge_text(current_.strictness);
        const float badge_w = (current_.strictness == Strictness::L3_Lockdown) ? 78.0f : 68.0f;
        D2D1_RECT_F badge_rc = D2D1::RectF(l, pr.top + 20.0f, l + badge_w, pr.top + 42.0f);
        brush_->SetColor(rgba(84, 174, 255, 0.20f));
        dc_rt_->FillRoundedRectangle(D2D1::RoundedRect(badge_rc, 11.0f, 11.0f), brush_.Get());
        brush_->SetColor(kAccentCyan);
        dc_rt_->DrawTextW(badge.c_str(), static_cast<UINT32>(badge.size()), fmt_small_center_.Get(), badge_rc, brush_.Get());

        if (!current_.trigger_reason.empty()) {
            const std::wstring timing = PlatformWin::to_wide(current_.trigger_reason);
            brush_->SetColor(kTextSecondary);
            dc_rt_->DrawTextW(timing.c_str(), static_cast<UINT32>(timing.size()), fmt_mono_.Get(),
                              D2D1::RectF(badge_rc.right + 10.0f, pr.top + 20.0f, r - 104.0f, pr.top + 42.0f), brush_.Get());
        }

        draw_btn(0, D2D1::RectF(r - 96.0f, pr.top + 18.0f, r, pr.top + 44.0f), L"Play Sound", 0, [this]() {
            if (audio_) {
                audio_->play_async(current_.pad);
                last_pad_ms_ = GetTickCount64();
            }
        });

        // Task Title
        const std::wstring title = PlatformWin::to_wide(current_.title);
        brush_->SetColor(kTextPrimary);
        dc_rt_->DrawTextW(title.c_str(), static_cast<UINT32>(title.size()), fmt_h1_.Get(),
                          D2D1::RectF(l, pr.top + 54.0f, r, pr.top + 86.0f), brush_.Get());

        // Details well: only render rows that actually have content (no empty "No linked app" noise)
        const bool has_step = !current_.tiny_action.empty();
        const bool has_link = !current_.launch_target.empty();
        if (has_step || has_link) {
            const float well_h = (has_step && has_link) ? 72.0f : 40.0f;
            const D2D1_RECT_F well = D2D1::RectF(l, pr.top + 96.0f, r, pr.top + 96.0f + well_h);
            brush_->SetColor(kWellBg);
            dc_rt_->FillRoundedRectangle(D2D1::RoundedRect(well, 10.0f, 10.0f), brush_.Get());
            brush_->SetColor(kWellBorder);
            dc_rt_->DrawRoundedRectangle(inset_rrect(well, 10.0f, 1.0f), brush_.Get(), 1.0f);

            float wy = well.top + 8.0f;
            if (has_step) {
                const std::wstring step_line = L"First 5 min: " + PlatformWin::to_wide(current_.tiny_action);
                brush_->SetColor(kTextSecondary);
                dc_rt_->DrawTextW(step_line.c_str(), static_cast<UINT32>(step_line.size()), fmt_body_.Get(),
                                  D2D1::RectF(well.left + 14.0f, wy, well.right - 14.0f, wy + 24.0f), brush_.Get());
                wy += 30.0f;
            }
            if (has_link) {
                const std::wstring target_line = L"Opens: " + PlatformWin::to_wide(current_.launch_target);
                brush_->SetColor(kAccentCyan);
                dc_rt_->DrawTextW(target_line.c_str(), static_cast<UINT32>(target_line.size()), fmt_mono_.Get(),
                                  D2D1::RectF(well.left + 14.0f, wy, well.right - 14.0f, wy + 24.0f), brush_.Get());
            }
        }

        // 3 clear action buttons across [l..r]
        const float by = pr.bottom - 58.0f;
        const float bh = 38.0f;
        const float gap = kLargeSpacing;
        const float w1 = 172.0f;
        const float w2 = 136.0f;
        const float x1 = l;
        const float x2 = x1 + w1 + gap;
        const float x3 = x2 + w2 + gap;

        draw_btn(1, D2D1::RectF(x1, by, x1 + w1, by + bh),
                 current_.launch_target.empty() ? L"Start Block" : L"Start & Open", 1, [this]() {
            auto ev = current_;
            hide_reminder();
            if (on_action_) on_action_(ev, ReminderAction::StartAndLaunch);
        });
        draw_btn(2, D2D1::RectF(x2, by, x2 + w2, by + bh), L"Start 5 min", 0, [this]() {
            auto ev = current_;
            hide_reminder();
            if (on_action_) on_action_(ev, ReminderAction::Just5Min);
        });
        draw_btn(3, D2D1::RectF(x3, by, r, by + bh), L"Delay 15 min", 0, [this]() {
            auto ev = current_;
            hide_reminder();
            if (on_action_) on_action_(ev, ReminderAction::Reschedule15m);
        });

        dc_rt_->SetTransform(D2D1::Matrix3x2F::Identity());
        dc_rt_->EndDraw();

        POINT pt_src{0, 0};
        SIZE sz_wnd{px_w_, px_h_};
        BLENDFUNCTION bf{};
        bf.BlendOp = AC_SRC_OVER;
        bf.SourceConstantAlpha = static_cast<BYTE>(std::clamp(static_cast<int>(std::round(anim_opacity_ * 255.0f)), 0, 255));
        bf.AlphaFormat = AC_SRC_ALPHA;
        UpdateLayeredWindow(hwnd_, hdc_screen, &pos_, &sz_wnd, hdc_mem, &pt_src, 0, &bf, ULW_ALPHA);
    }

    SelectObject(hdc_mem, old);
    DeleteObject(hbm);
    DeleteDC(hdc_mem);
    ReleaseDC(nullptr, hdc_screen);
}

} // namespace lucent::win
