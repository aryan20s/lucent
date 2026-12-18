#pragma once

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <string>

namespace lucent::win {

struct TelemetryDelta {
    static constexpr int kGridW = 64;
    static constexpr int kGridH = 36;
    static constexpr int kGridCells = kGridW * kGridH;

    double mouse_meters = 0.0;
    uint32_t clicks = 0;
    uint32_t total_keys = 0;
    bool has_move_samples = false;
    bool has_click_samples = false;
    std::array<uint32_t, 30> key_buckets{};
    std::array<uint32_t, kGridCells> move_cells{};
    std::array<uint32_t, kGridCells> click_cells{};
};

// Zero-hook, zero-cursor-lag Windows Raw Input (RIDEV_INPUTSINK) telemetry monitor.
// Uses physical mouse sensor CPI/DPI (default 800 CPI, user-calibratable in-app!) to compute
// accurate physical desk distance in meters and captures continuous 64x36 movement + click density grids.
class WindowsTelemetry {
public:
    WindowsTelemetry() = default;
    ~WindowsTelemetry();

    bool start(HINSTANCE hInstance);
    void stop();
    bool is_running() const noexcept { return hwnd_ != nullptr; }

    void set_mouse_cpi(double cpi) noexcept;
    double mouse_cpi() const noexcept { return mouse_cpi_.load(std::memory_order_relaxed); }

    void start_calibration() noexcept;
    void stop_calibration() noexcept;
    bool is_calibrating() const noexcept { return calibrating_.load(std::memory_order_relaxed); }
    double calibration_raw_counts() const noexcept;
    double calibration_straight_counts() const noexcept;

    void refresh_cached_state();
    TelemetryDelta drain();

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void handle_raw_input(HRAWINPUT hraw);
    static int vk_to_bucket(uint32_t vk) noexcept;

    HWND hwnd_ = nullptr;
    std::atomic<double> mouse_cpi_{800.0};
    float screen_x_ = 0.0f;
    float screen_y_ = 0.0f;
    float screen_w_ = 1920.0f;
    float screen_h_ = 1080.0f;
    std::atomic<bool> sensitive_fg_{false};

    std::atomic<bool> calibrating_{false};
    std::atomic<int64_t> cal_dx_{0};
    std::atomic<int64_t> cal_dy_{0};
    std::atomic<uint64_t> cal_path_milli_{0};

    std::atomic<uint64_t> mouse_micrometers_{0};
    std::atomic<uint32_t> clicks_{0};
    std::atomic<uint32_t> total_keys_{0};
    std::atomic<bool> dirty_move_{false};
    std::atomic<bool> dirty_click_{false};
    std::array<std::atomic<uint32_t>, 30> key_buckets_{};
    // Last key-down tick per scan code while held, 0 when up; only the input thread uses it.
    // Windows repeats a held key at least every 400 ms after a first delay of at most 1 s.
    static constexpr ULONGLONG kRepeatGapMs = 1500;
    std::array<ULONGLONG, 512> key_down_ms_{};
    std::array<std::atomic<uint32_t>, TelemetryDelta::kGridCells> move_cells_{};
    std::array<std::atomic<uint32_t>, TelemetryDelta::kGridCells> click_cells_{};
};

} // namespace lucent::win
