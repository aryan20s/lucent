#pragma once

#include "app_window.hpp"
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

constexpr const wchar_t* kKeyLabels[30] = {
    L"Q", L"W", L"E", L"R", L"T", L"Y", L"U", L"I", L"O", L"P", L"Bksp",
    L"A", L"S", L"D", L"F", L"G", L"H", L"J", L"K", L"L", L"Enter",
    L"Shift", L"Z", L"X", L"C", L"V", L"B", L"N", L"M", L"Space"
};

// The rhythm shared by every form
constexpr float kDlgTitleStep = 40.0f; // title row (28) + 12
constexpr float kLabelH       = 17.0f;
constexpr float kLabelStep    = 19.0f; // label + 2
constexpr float kFieldH       = 34.0f; // text inputs and in-form buttons
constexpr float kChoiceH      = 28.0f; // segmented choices
constexpr float kFormGap      = 12.0f;
constexpr float kHintGap      = 4.0f;  // control to its help line
constexpr float kHintH        = 18.0f;
constexpr float kErrH         = 32.0f;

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

// Card title band from `left` to `right`, at the shared title offset of card `c`.
inline D2D1_RECT_F card_title_band(D2D1_RECT_F c, float left, float right) noexcept {
    using namespace lucent::ui::theme;
    return D2D1::RectF(left, c.top + kCardTitleTop, right, c.top + kCardTitleTop + kCardTitleH);
}

// Height of a titled card holding `n` stacked rows of `row_h`.
inline float list_card_height(size_t n, float row_h) noexcept {
    using namespace lucent::ui::theme;
    const float rows = static_cast<float>(n);
    return kCardHeaderH + rows * (row_h + kRowGap) - kRowGap + kCardPadding;
}

// A control of width `w` and height `h`, right-aligned at `right` and vertically centered in `row`.
inline D2D1_RECT_F centered_in_row(D2D1_RECT_F row, float right, float w, float h) noexcept {
    const float top = std::floor((row.top + row.bottom - h) * 0.5f);
    return D2D1::RectF(right - w, top, right, top + h);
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

namespace lucent::win {

template <class OnSelect>
void AppWindow::draw_segmented(D2D1_RECT_F row, std::initializer_list<std::wstring_view> labels, int selected,
                               const char* id_prefix, OnSelect on_select, float gap,
                               std::initializer_list<float> widths) {
    const int n = static_cast<int>(labels.size());
    if (n <= 0) return;
    float fixed = 0.0f;
    int flex = 0;
    for (int i = 0; i < n; ++i) {
        const float wi = (i < static_cast<int>(widths.size())) ? widths.begin()[i] : 0.0f;
        if (wi > 0.0f) fixed += wi; else ++flex;
    }
    const float avail = (row.right - row.left) - gap * static_cast<float>(n - 1);
    const float flex_w = flex > 0 ? std::max(0.0f, (avail - fixed) / static_cast<float>(flex)) : 0.0f;

    char id[32]{};
    float x = row.left;
    int i = 0;
    for (std::wstring_view label : labels) {
        const float wi = (i < static_cast<int>(widths.size()) && widths.begin()[i] > 0.0f) ? widths.begin()[i] : flex_w;
        std::snprintf(id, sizeof(id), "%s%d", id_prefix, i);
        draw_button(D2D1::RectF(x, row.top, x + wi, row.bottom), label, id, selected == i ? 5 : 0,
                    [on_select, i]() { on_select(i); });
        x += wi + gap;
        ++i;
    }
}

} // namespace lucent::win
