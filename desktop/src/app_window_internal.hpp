#pragma once

#include "app_window.hpp"
#include "keyboard.hpp"
#include "lucent/pad_synth.hpp"
#include "theme.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <format>
#include <string>

namespace lucent::win::detail {

constexpr UINT_PTR kTimerSecId   = 3;
constexpr UINT kMsgTrayIcon      = WM_APP + 10;
constexpr UINT kMsgActivityChg   = WM_APP + 55;
constexpr UINT kMsgGeminiResult  = WM_APP + 56;
constexpr UINT kMsgBrowserAct    = WM_APP + 57;
constexpr UINT kTrayIconId       = 1001;
constexpr UINT kCmdTrayOpen      = 2001;
constexpr UINT kCmdTrayQuick     = 2002;
constexpr UINT kCmdTraySight     = 2003;
constexpr UINT kCmdTrayQuit      = 2004;
constexpr UINT kCmdTrayRestart   = 2005;

inline bool pt_in_rect(float x, float y, D2D1_RECT_F r) noexcept {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

// The shared colour of a life bucket (Rest has none of its own and draws as Work).
inline D2D1_COLOR_F bucket_color(LifeBucket b) noexcept {
    using namespace lucent::ui::theme;
    switch (b) {
    case LifeBucket::Hobby: return kBucketHobby;
    case LifeBucket::Fun:   return kBucketFun;
    default:                return kBucketWork;
    }
}

// The colour of a category wherever it shows: timeline, breakdown, badges and the rules list. A custom
// category takes its life bucket's colour; time in no bucket stays grey.
inline D2D1_COLOR_F category_color(const std::string& cat, LifeBucket b, bool afk) noexcept {
    using namespace lucent::ui::theme;
    if (afk) return rgba(120, 144, 174, 0.35f);
    if (cat == "Mindless Drift") return kBucketDrift;
    if (cat == "Communication") return kAccentAmber;
    if (cat == "System" || b == LifeBucket::Rest) return rgba(154, 186, 224, 0.72f);
    return bucket_color(b);
}

inline int64_t now_epoch() noexcept {
    return static_cast<int64_t>(std::time(nullptr));
}

inline int64_t qpc_now() noexcept {
    return std::chrono::steady_clock::now().time_since_epoch().count();
}

inline float exp_lerp(float cur, float target, float speed, float dt) noexcept {
    const float k = 1.0f - std::exp(-speed * dt);
    const float next = cur + (target - cur) * k;
    return (std::abs(target - next) < 0.0015f) ? target : next;
}

inline D2D1_COLOR_F lerp_col(D2D1_COLOR_F a, D2D1_COLOR_F b, float t) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    return D2D1_COLOR_F{
        a.r + (b.r - a.r) * t,
        a.g + (b.g - a.g) * t,
        a.b + (b.b - a.b) * t,
        a.a + (b.a - a.a) * t
    };
}

inline std::string now_timestamp_short() {
    std::time_t tt = std::time(nullptr);
    std::tm tm_val{};
    localtime_s(&tm_val, &tt);
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%02d-%02d %02d:%02d",
                  tm_val.tm_mon + 1, tm_val.tm_mday, tm_val.tm_hour, tm_val.tm_min);
    return std::string(buf);
}

// "45 min", "1 h", "1 h 30 min"
inline std::string dur_text(int m) {
    if (m < 60) return std::to_string(m) + " min";
    if (m % 60 == 0) return std::to_string(m / 60) + " h";
    return std::to_string(m / 60) + " h " + std::to_string(m % 60) + " min";
}

// The local time of an instant: "19:30"
inline std::string clock_of(int64_t epoch_s) {
    return hhmm_of(static_cast<int>((epoch_s - local_epoch_at(local_day_of(epoch_s), 0)) / 60));
}

// "14:00 – 14:45"; a block that runs to midnight ends at 00:00
inline std::string span_text(int start_min, int dur_min) {
    return hhmm_of(start_min) + " – " + hhmm_of(std::min(start_min + dur_min, 24 * 60));
}

// "Today, Fri 18 Dec", "Tomorrow, …", "Yesterday, …", else the short date (with a year when not this one)
inline std::string date_word(int64_t day, int64_t today) {
    const int64_t d = day - today;
    const char* rel = d == 0 ? "Today, " : (d == 1 ? "Tomorrow, " : (d == -1 ? "Yesterday, " : ""));
    return rel + short_date(day, today);
}

// Whether a reminder sound differs from the default pad (its seed and timbre aside).
inline bool pad_tuned(const PadConfig& p) noexcept {
    const PadConfig d{};
    return p.min_hz != d.min_hz || p.max_hz != d.max_hz || p.step_sec != d.step_sec || p.note_count != d.note_count ||
           p.attack_sec != d.attack_sec || p.release_sec != d.release_sec || p.warmth_hz != d.warmth_hz;
}

inline std::wstring format_duration_hm(int64_t secs) {
    const int64_t s = std::max<int64_t>(0, secs);
    wchar_t buf[32]{};
    if (s >= 3600) {
        const long long h = static_cast<long long>(s / 3600);
        const long long m = static_cast<long long>((s % 3600) / 60);
        if (m > 0) std::swprintf(buf, 32, L"%lld h %lld min", h, m);
        else std::swprintf(buf, 32, L"%lld h", h);
    } else if (s >= 60) {
        std::swprintf(buf, 32, L"%lld min", static_cast<long long>(s / 60));
    } else {
        std::swprintf(buf, 32, L"%lld s", static_cast<long long>(s));
    }
    return std::wstring(buf);
}

} // namespace lucent::win::detail
