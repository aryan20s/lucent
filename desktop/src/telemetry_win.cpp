#include "telemetry_win.hpp"
#include "lucent/activity.hpp"
#include "platform_win.hpp"

#include <algorithm>
#include <cmath>

namespace lucent::win {

WindowsTelemetry::~WindowsTelemetry() {
    stop();
}

int WindowsTelemetry::vk_to_bucket(uint32_t vk) noexcept {
    static constexpr uint32_t kMap[30] = {
        'Q','W','E','R','T','Y','U','I','O','P', VK_BACK,
        'A','S','D','F','G','H','J','K','L', VK_RETURN,
        VK_LSHIFT,'Z','X','C','V','B','N','M', VK_SPACE
    };
    if (vk == VK_RSHIFT) return 21;
    for (int i = 0; i < 30; ++i) {
        if (kMap[i] == vk) return i;
    }
    return -1;
}

void WindowsTelemetry::set_mouse_cpi(double cpi) noexcept {
    mouse_cpi_.store(std::clamp(cpi, 100.0, 30000.0), std::memory_order_relaxed);
}

void WindowsTelemetry::start_calibration() noexcept {
    cal_dx_.store(0, std::memory_order_relaxed);
    cal_dy_.store(0, std::memory_order_relaxed);
    cal_path_milli_.store(0, std::memory_order_relaxed);
    calibrating_.store(true, std::memory_order_relaxed);
}

void WindowsTelemetry::stop_calibration() noexcept {
    calibrating_.store(false, std::memory_order_relaxed);
}

double WindowsTelemetry::calibration_raw_counts() const noexcept {
    return static_cast<double>(cal_path_milli_.load(std::memory_order_relaxed)) / 1000.0;
}

double WindowsTelemetry::calibration_straight_counts() const noexcept {
    const double dx = static_cast<double>(cal_dx_.load(std::memory_order_relaxed));
    const double dy = static_cast<double>(cal_dy_.load(std::memory_order_relaxed));
    return std::hypot(dx, dy);
}

bool WindowsTelemetry::start(HINSTANCE hInstance) {
    if (hwnd_) return true;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &WindowsTelemetry::wnd_proc;
    wc.hInstance = hInstance;
    wc.lpszClassName = L"LucentRawInputSink";
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(
        0, wc.lpszClassName, L"", 0,
        0, 0, 0, 0,
        HWND_MESSAGE, nullptr, hInstance, this);
    if (!hwnd_) return false;

    refresh_cached_state();

    RAWINPUTDEVICE rids[2]{};
    rids[0].usUsagePage = 0x01;
    rids[0].usUsage = 0x02;
    rids[0].dwFlags = RIDEV_INPUTSINK;
    rids[0].hwndTarget = hwnd_;

    rids[1].usUsagePage = 0x01;
    rids[1].usUsage = 0x06;
    rids[1].dwFlags = RIDEV_INPUTSINK;
    rids[1].hwndTarget = hwnd_;

    if (!RegisterRawInputDevices(rids, 2, sizeof(RAWINPUTDEVICE))) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
        return false;
    }
    return true;
}

void WindowsTelemetry::stop() {
    if (hwnd_) {
        RAWINPUTDEVICE rids[2]{};
        rids[0].usUsagePage = 0x01;
        rids[0].usUsage = 0x02;
        rids[0].dwFlags = RIDEV_REMOVE;
        rids[1].usUsagePage = 0x01;
        rids[1].usUsage = 0x06;
        rids[1].dwFlags = RIDEV_REMOVE;
        RegisterRawInputDevices(rids, 2, sizeof(RAWINPUTDEVICE));

        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void WindowsTelemetry::refresh_cached_state() {
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw > 0 && vh > 0) {
        screen_x_ = static_cast<float>(vx);
        screen_y_ = static_cast<float>(vy);
        screen_w_ = static_cast<float>(vw);
        screen_h_ = static_cast<float>(vh);
    } else {
        screen_x_ = 0.0f;
        screen_y_ = 0.0f;
        screen_w_ = static_cast<float>(std::max(1, GetSystemMetrics(SM_CXSCREEN)));
        screen_h_ = static_cast<float>(std::max(1, GetSystemMetrics(SM_CYSCREEN)));
    }

    const ForegroundInfo fg = PlatformWin::active_foreground_info();
    const bool sensitive = ActivityTracker::is_sensitive_window(fg.exe_name, fg.window_title);
    sensitive_fg_.store(sensitive, std::memory_order_relaxed);
}

LRESULT CALLBACK WindowsTelemetry::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    WindowsTelemetry* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
        self = static_cast<WindowsTelemetry*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<WindowsTelemetry*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (msg == WM_INPUT && self) {
        self->handle_raw_input(reinterpret_cast<HRAWINPUT>(lp));
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void WindowsTelemetry::handle_raw_input(HRAWINPUT hraw) {
    RAWINPUT raw{};
    UINT sz = sizeof(raw);
    if (GetRawInputData(hraw, RID_INPUT, &raw, &sz, sizeof(RAWINPUTHEADER)) == static_cast<UINT>(-1)) {
        return;
    }

    if (raw.header.dwType == RIM_TYPEMOUSE) {
        const RAWMOUSE& m = raw.data.mouse;
        const bool moved = ((m.usFlags & MOUSE_MOVE_ABSOLUTE) == 0 && (m.lLastX != 0 || m.lLastY != 0));
        const bool clicked = (m.usButtonFlags & (RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_RIGHT_BUTTON_DOWN | RI_MOUSE_MIDDLE_BUTTON_DOWN)) != 0;

        POINT pt{};
        const bool has_pt = (moved || clicked) && GetCursorPos(&pt);
        const int gx = has_pt ? std::clamp(static_cast<int>(((static_cast<float>(pt.x) - screen_x_) / screen_w_) * TelemetryDelta::kGridW), 0, TelemetryDelta::kGridW - 1) : 0;
        const int gy = has_pt ? std::clamp(static_cast<int>(((static_cast<float>(pt.y) - screen_y_) / screen_h_) * TelemetryDelta::kGridH), 0, TelemetryDelta::kGridH - 1) : 0;
        const size_t cell_idx = static_cast<size_t>(gy * TelemetryDelta::kGridW + gx);

        if (moved) {
            const double counts = std::hypot(static_cast<double>(m.lLastX), static_cast<double>(m.lLastY));
            if (calibrating_.load(std::memory_order_relaxed)) {
                cal_dx_.fetch_add(m.lLastX, std::memory_order_relaxed);
                cal_dy_.fetch_add(m.lLastY, std::memory_order_relaxed);
                cal_path_milli_.fetch_add(static_cast<uint64_t>(counts * 1000.0), std::memory_order_relaxed);
            }
            const double cpi = mouse_cpi_.load(std::memory_order_relaxed);
            const double meters = (counts / std::max(100.0, cpi)) * 0.0254;
            if (meters > 0.0 && meters < 1.5) {
                const uint64_t um = static_cast<uint64_t>(meters * 1000000.0);
                mouse_micrometers_.fetch_add(um, std::memory_order_relaxed);
            }
            if (has_pt) {
                move_cells_[cell_idx].fetch_add(1, std::memory_order_relaxed);
                dirty_move_.store(true, std::memory_order_relaxed);
            }
        }

        if (clicked) {
            clicks_.fetch_add(1, std::memory_order_relaxed);
            if (has_pt) {
                click_cells_[cell_idx].fetch_add(1, std::memory_order_relaxed);
                dirty_click_.store(true, std::memory_order_relaxed);
            }
        }
    } else if (raw.header.dwType == RIM_TYPEKEYBOARD) {
        const RAWKEYBOARD& k = raw.data.keyboard;
        // A held key auto-repeats as more key-downs with no key-up between them: count a key only
        // when it goes down from up. Keys are told apart by scan code (E0 marks the extended
        // twins, such as the right Ctrl). A key-up can go missing (it was released on the secure
        // desktop), so a key-down after a longer gap than any auto-repeat counts again.
        const size_t key = (k.MakeCode & 0xFFu) | ((k.Flags & RI_KEY_E0) ? 0x100u : 0u);
        const ULONGLONG now_ms = GetTickCount64();
        bool fresh = true;
        if (k.Flags & RI_KEY_BREAK) {
            key_down_ms_[key] = 0;
            fresh = false;
        } else {
            fresh = key_down_ms_[key] == 0 || now_ms - key_down_ms_[key] > kRepeatGapMs;
            key_down_ms_[key] = now_ms;
        }
        if (fresh && !sensitive_fg_.load(std::memory_order_relaxed)) {
            total_keys_.fetch_add(1, std::memory_order_relaxed);
            const int b = vk_to_bucket(k.VKey);
            if (b >= 0 && b < 30) {
                key_buckets_[static_cast<size_t>(b)].fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
}

TelemetryDelta WindowsTelemetry::drain() {
    TelemetryDelta out{};
    const uint64_t um = mouse_micrometers_.exchange(0, std::memory_order_relaxed);
    out.mouse_meters = static_cast<double>(um) / 1000000.0;
    out.clicks = clicks_.exchange(0, std::memory_order_relaxed);
    out.total_keys = total_keys_.exchange(0, std::memory_order_relaxed);
    for (size_t i = 0; i < 30; ++i) {
        out.key_buckets[i] = key_buckets_[i].exchange(0, std::memory_order_relaxed);
    }
    if (dirty_move_.exchange(false, std::memory_order_relaxed)) {
        out.has_move_samples = true;
        for (size_t i = 0; i < TelemetryDelta::kGridCells; ++i) {
            out.move_cells[i] = move_cells_[i].exchange(0, std::memory_order_relaxed);
        }
    }
    if (dirty_click_.exchange(false, std::memory_order_relaxed)) {
        out.has_click_samples = true;
        for (size_t i = 0; i < TelemetryDelta::kGridCells; ++i) {
            out.click_cells[i] = click_cells_[i].exchange(0, std::memory_order_relaxed);
        }
    }
    return out;
}

} // namespace lucent::win
