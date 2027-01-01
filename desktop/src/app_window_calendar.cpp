#include "app_window_internal.hpp"
#include "lucent/text_util.hpp"

#include <cstring>

namespace lucent::win {

using namespace lucent::ui::theme;
using namespace lucent::win::detail;

// ============================================================================
// SCHEDULE: a Day / Week / Month calendar of time blocks, with a side panel for
// planned time, habits and the selected block. Occurrences are worked out once per
// range and data change (cal_ensure_items), never per frame.
// ============================================================================

namespace {

constexpr float kHourColW    = 54.0f;
constexpr float kCalHeadH    = 44.0f;
constexpr float kCalRight    = 14.0f;   // room for the grid's scrollbar
constexpr float kPanelW      = 340.0f;
constexpr float kDockMinW    = 1000.0f; // content width that fits the calendar beside the side panel
constexpr float kPopPad      = 20.0f;
constexpr float kQuickAddW   = 320.0f;
constexpr float kScopeW      = 360.0f;
constexpr float kMiniMonthW  = 300.0f;
constexpr float kResizeEdge  = 7.0f;
constexpr int kMinutesPerDay = 24 * 60;
constexpr D2D1_COLOR_F kEventBase = kPanel;
constexpr int kWeekOrder[7] = {1, 2, 3, 4, 5, 6, 0}; // Monday first

constexpr const wchar_t* kHourLabels[24] = {
    L"00:00", L"01:00", L"02:00", L"03:00", L"04:00", L"05:00",
    L"06:00", L"07:00", L"08:00", L"09:00", L"10:00", L"11:00",
    L"12:00", L"13:00", L"14:00", L"15:00", L"16:00", L"17:00",
    L"18:00", L"19:00", L"20:00", L"21:00", L"22:00", L"23:00"
};
constexpr const wchar_t* kDayNums[32] = {
    L"0", L"1", L"2", L"3", L"4", L"5", L"6", L"7", L"8", L"9",
    L"10", L"11", L"12", L"13", L"14", L"15", L"16", L"17", L"18", L"19",
    L"20", L"21", L"22", L"23", L"24", L"25", L"26", L"27", L"28", L"29",
    L"30", L"31"
};
constexpr int kDayOffsets[7] = {0, 1, 2, 3, 4, 5, 6};
constexpr const wchar_t* kWdLabels[3][7] = {
    {L"Sun", L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat"},
    {L"Sunday", L"Monday", L"Tuesday", L"Wednesday", L"Thursday", L"Friday", L"Saturday"},
    {L"Su", L"Mo", L"Tu", L"We", L"Th", L"Fr", L"Sa"}
};

std::wstring W(const std::string& s) { return PlatformWin::to_wide(s); }

// An opaque event fill: `p` of the bucket colour over the grid's base, like CSS color-mix.
D2D1_COLOR_F mix_over_base(D2D1_COLOR_F c, float p) noexcept {
    return D2D1_COLOR_F{c.r * p + kEventBase.r * (1.0f - p), c.g * p + kEventBase.g * (1.0f - p),
                        c.b * p + kEventBase.b * (1.0f - p), 1.0f};
}

// How strongly a block shows its bucket's colour: gone by, ahead, or running now.
constexpr float event_strength(bool past, bool active) noexcept { return active ? 0.60f : past ? 0.14f : 0.30f; }

int snap_to(float v, int q) noexcept { return static_cast<int>(std::lround(v / static_cast<float>(q))) * q; }

int bucket_index(LifeBucket b) noexcept {
    return b == LifeBucket::Hobby ? 1 : (b == LifeBucket::Fun ? 2 : 0);
}

template <class Item>
int item_end(const Item& it) noexcept {
    return std::min(it.o.start_min + it.o.duration_min, kMinutesPerDay);
}

// Side-by-side lanes for overlapping blocks of one day.
template <class Item>
void layout_lanes(std::vector<Item>& items) {
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        if (a.o.start_min != b.o.start_min) return a.o.start_min < b.o.start_min;
        return item_end(a) > item_end(b);
    });
    size_t g0 = 0;
    int group_end = -1;
    auto flush = [&](size_t g1) {
        std::vector<int> lane_end;
        for (size_t i = g0; i < g1; ++i) {
            Item& it = items[i];
            int lane = -1;
            for (size_t l = 0; l < lane_end.size(); ++l) {
                if (lane_end[l] <= it.o.start_min) { lane = static_cast<int>(l); break; }
            }
            if (lane < 0) { lane = static_cast<int>(lane_end.size()); lane_end.push_back(0); }
            lane_end[static_cast<size_t>(lane)] = item_end(it);
            it.lane = lane;
        }
        for (size_t i = g0; i < g1; ++i) items[i].lanes = std::max(1, static_cast<int>(lane_end.size()));
        g0 = g1;
    };
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > g0 && items[i].o.start_min >= group_end) flush(i);
        group_end = (i == g0) ? item_end(items[i]) : std::max(group_end, item_end(items[i]));
    }
    flush(items.size());
}

// A popover beside `anchor`: to its right, else its left, kept inside the window.
D2D1_RECT_F place_beside(D2D1_RECT_F anchor, float pw, float ph, float w, float h) noexcept {
    float x = anchor.right + 8.0f;
    if (x + pw > w - 8.0f) x = anchor.left - pw - 8.0f;
    x = std::clamp(x, 8.0f, std::max(8.0f, w - pw - 8.0f));
    const float y = std::clamp(anchor.top, 8.0f, std::max(8.0f, h - ph - 8.0f));
    return D2D1::RectF(std::floor(x), std::floor(y), std::floor(x + pw), std::floor(y + ph));
}

int64_t first_of_month(int64_t day) noexcept {
    int y = 0, m = 0, d = 0;
    civil_from_days(day, y, m, d);
    return days_from_civil(y, m, 1);
}

int64_t add_months(int64_t month_first, int n) noexcept {
    int y = 0, m = 0, d = 0;
    civil_from_days(month_first, y, m, d);
    int idx = y * 12 + (m - 1) + n;
    return days_from_civil(idx / 12, idx % 12 + 1, 1);
}

int local_minute_now(int64_t now_s) noexcept {
    return static_cast<int>(std::clamp<int64_t>((now_s - local_epoch_at(local_day_of(now_s), 0)) / 60, 0, kMinutesPerDay - 1));
}

} // namespace

// ----------------------------------------------------------------------------
// Text measuring (layouts are made only where text must wrap or be measured)
// ----------------------------------------------------------------------------

float AppWindow::measure_text_w(std::wstring_view s, IDWriteTextFormat* fmt) {
    if (s.empty()) return 0.0f;
    if (const auto* entry = text_cache_.lookup_or_create(dwrite_.Get(), fmt, s, 4000.0f, 200.0f, dpi_)) {
        return entry->width_inc_ws;
    }
    return static_cast<float>(s.size()) * 7.5f;
}

float AppWindow::measure_text_wrapped(std::wstring_view s, float w, IDWriteTextFormat* fmt) {
    if (s.empty()) return 0.0f;
    if (const auto* entry = text_cache_.lookup_or_create(dwrite_.Get(), fmt, s, std::max(1.0f, w), 4000.0f, dpi_)) {
        return std::ceil(entry->height);
    }
    return 18.0f;
}

float AppWindow::draw_text_wrapped(std::wstring_view s, float x, float y, float w, IDWriteTextFormat* fmt, D2D1_COLOR_F col) {
    if (s.empty()) return 0.0f;
    const auto* entry = text_cache_.lookup_or_create(dwrite_.Get(), fmt, s, std::max(1.0f, w), 4000.0f, dpi_);
    if (!entry) return 0.0f;
    brush_->SetColor(col);
    TextRunCache::draw_entry(dc_.Get(), *entry, x, y, brush_.Get(), dpi_);
    return std::ceil(entry->height);
}

// ----------------------------------------------------------------------------
// Range and occurrences
// ----------------------------------------------------------------------------

void AppWindow::cal_visible_range(int64_t& first, int& n) const {
    const int64_t a = (cal_anchor_ == kNoDay) ? local_day_of(now_epoch()) : cal_anchor_;
    if (cal_view_ == 0) { first = a; n = 1; return; }
    if (cal_view_ == 1) { first = monday_of(a); n = 7; return; }
    first = monday_of(first_of_month(a));
    n = 42;
}

void AppWindow::cal_ensure_items(int64_t first, int n, int64_t now_s) {
    const int64_t today = local_day_of(now_s);
    if (cal_items_gen_ == data_gen_ && cal_items_first_ == first && cal_items_n_ == n && cal_items_today_ == today) return;
    cal_items_gen_ = data_gen_;
    cal_items_first_ = first;
    cal_items_n_ = n;
    cal_items_today_ = today;
    cal_items_.assign(static_cast<size_t>(n), {});
    // A block is done for the logical day its start falls on
    const auto done_keys = db_.list_task_completions(day_key(first - 1), day_key(first + n));
    for (size_t ti = 0; ti < tasks_.size(); ++ti) {
        const TaskBlock& t = tasks_[ti];
        const bool repeating = task_is_repeating(t);
        for (int i = 0; i < n; ++i) {
            for (const Occurrence& o : occurrences_on(t, first + i, now_s)) {
                CalItem it{};
                it.task = ti;
                it.o = o;
                const std::string logical = sched_.day_bucket(o.start_epoch_s);
                it.done = (!repeating && t.completed) || t.last_completed_day == logical ||
                          done_keys.count(t.id + "|" + logical) > 0;
                it.title_w = W(t.title);
                it.span_w = W(span_text(o.start_min, o.duration_min));
                it.start_w = std::format(L"{:02d}:{:02d}", o.start_min / 60, o.start_min % 60);
                cal_items_[static_cast<size_t>(i)].push_back(std::move(it));
            }
        }
    }
    for (auto& day : cal_items_) layout_lanes(day);
}

const AppWindow::CalItem* AppWindow::cal_find_item(const CalSelection& s, int* day_idx) const {
    const int64_t i = s.day - cal_items_first_;
    if (i < 0 || i >= static_cast<int64_t>(cal_items_.size())) return nullptr;
    for (const auto& it : cal_items_[static_cast<size_t>(i)]) {
        if (it.task < tasks_.size() && tasks_[it.task].id == s.task_id && it.o.series_day == s.series_day) {
            if (day_idx) *day_idx = static_cast<int>(i);
            return &it;
        }
    }
    return nullptr;
}

std::wstring AppWindow::cal_range_label() const {
    const int64_t a = (cal_anchor_ == kNoDay) ? local_day_of(now_epoch()) : cal_anchor_;
    if (cal_view_ == 0) return W(long_date(a));
    int y = 0, m = 0, d = 0;
    if (cal_view_ == 2) {
        civil_from_days(a, y, m, d);
        return W(std::string(month_name(m)) + " " + std::to_string(y));
    }
    const int64_t s = monday_of(a);
    int y1 = 0, m1 = 0, d1 = 0, y2 = 0, m2 = 0, d2 = 0;
    civil_from_days(s, y1, m1, d1);
    civil_from_days(s + 6, y2, m2, d2);
    std::string out;
    if (y1 == y2 && m1 == m2) {
        out = std::to_string(d1) + " – " + std::to_string(d2) + " " + month_name(m1) + " " + std::to_string(y1);
    } else if (y1 == y2) {
        out = std::to_string(d1) + " " + month_short(m1) + " – " + std::to_string(d2) + " " + month_short(m2) + " " + std::to_string(y2);
    } else {
        out = std::to_string(d1) + " " + month_short(m1) + " " + std::to_string(y1) + " – " +
              std::to_string(d2) + " " + month_short(m2) + " " + std::to_string(y2);
    }
    return W(out);
}

// ----------------------------------------------------------------------------
// Navigation, selection and popovers
// ----------------------------------------------------------------------------

void AppWindow::cal_step(int dir) {
    int64_t a = (cal_anchor_ == kNoDay) ? local_day_of(now_epoch()) : cal_anchor_;
    if (cal_view_ == 0) a += dir;
    else if (cal_view_ == 1) a += 7 * dir;
    else a = add_months(first_of_month(a), dir);
    cal_anchor_ = a;
    cal_clear_selection();
    cal_close_popovers();
}

void AppWindow::cal_set_view(int view) {
    cal_view_ = std::clamp(view, 0, 2);
    cal_clear_selection();
    cal_close_popovers();
}

void AppWindow::cal_go_today() {
    cal_anchor_ = kNoDay;
    cal_scroll_view_ = -1;
    cal_scroll_first_ = kNoDay;
    cal_clear_selection();
    cal_close_popovers();
}

void AppWindow::cal_select(const std::string& task_id, int64_t series_day, int64_t day) {
    cal_has_sel_ = true;
    cal_sel_ = CalSelection{task_id, series_day, day};
    cal_panel_scroll_ = 0.0f;
    request_redraw();
}

void AppWindow::cal_clear_selection() {
    cal_has_sel_ = false;
    request_redraw();
}

void AppWindow::cal_close_popovers() {
    if (focused_field_ == TextFieldId::QuickTitle || focused_field_ == TextFieldId::QuickStep) {
        focused_field_ = TextFieldId::None;
        caret_to_end();
    }
    cal_qa_.open = false;
    cal_scope_ = CalScope{};
    if (mm_.target == MiniMonthTarget::CalendarRange) mm_.open = false;
    if (cal_drag_.pending) cal_drag_ = CalDrag{};
    request_redraw();
}

void AppWindow::open_mini_month(MiniMonthTarget target, int64_t selected, D2D1_RECT_F anchor) {
    if (mm_.open && mm_.target == target) {
        mm_.open = false;
        request_redraw();
        return;
    }
    mm_ = MiniMonth{true, target, first_of_month(selected), selected, anchor, {}};
    request_redraw();
}

void AppWindow::mini_month_pick(int64_t day) {
    switch (mm_.target) {
    case MiniMonthTarget::CalendarRange:
        cal_anchor_ = day;
        cal_clear_selection();
        break;
    case MiniMonthTarget::FirstDay:
        comp_date_ = day;
        comp_date_changed_ = true;
        if (comp_rep_end_ == 1 && comp_until_ < day) comp_until_ = day;
        break;
    case MiniMonthTarget::UntilDay:
        comp_until_ = day;
        break;
    case MiniMonthTarget::DueDay:
        comp_due_day_ = day_key(day);
        break;
    }
    mm_.open = false;
    request_redraw();
}

void AppWindow::cal_reveal_task(const std::string& task_id) {
    const auto t = std::find_if(tasks_.begin(), tasks_.end(), [&](const TaskBlock& x) { return x.id == task_id; });
    if (t == tasks_.end()) return;
    const int64_t now_s = now_epoch();
    const int64_t today = local_day_of(now_s);
    int64_t first = 0;
    int n = 0;
    cal_visible_range(first, n);
    cal_ensure_items(first, n, now_s);
    for (int i = 0; i < n; ++i) {
        for (const auto& it : cal_items_[static_cast<size_t>(i)]) {
            if (tasks_[it.task].id != task_id) continue;
            cal_select(task_id, it.o.series_day, it.o.day);
            cal_reveal_min_ = it.o.start_min;
            return;
        }
    }
    // Not in view: show the range of its next day
    const int64_t f = task_first_day(*t);
    const int64_t from = (f != kNoDay && f > today) ? f : (task_is_repeating(*t) ? today : (f != kNoDay ? f : today));
    for (int64_t d = from; d < from + 400; ++d) {
        const auto occ = occurrences_on(*t, d, now_s);
        if (occ.empty()) continue;
        cal_anchor_ = d;
        cal_select(task_id, occ.front().series_day, d);
        cal_reveal_min_ = occ.front().start_min;
        return;
    }
}

void AppWindow::cal_replace_task(const TaskBlock& before, const TaskBlock& after, const std::wstring& toast) {
    delete_with_undo(toast,
        [this, after]() { db_.upsert_task(after); reload_cache(); },
        [this, before]() { db_.upsert_task(before); reload_cache(); });
}

void AppWindow::cal_set_exception(const TaskBlock& t, const Occurrence& o, int64_t day, int start, int dur, std::wstring msg) {
    TaskBlock after = t;
    const std::string series = day_key(o.series_day);
    std::erase_if(after.exceptions, [&](const TaskException& x) { return x.series_day == series; });
    const int usual = std::max(0, minute_of_day(t.start_time));
    if (day == o.series_day && start == usual && dur == t.duration_minutes) {
        msg = W(t.title + " is back to its usual time on " + short_date(o.series_day, local_day_of(now_epoch())));
    } else {
        after.exceptions.push_back(TaskException{series, false, day_key(day), hhmm_of(start), dur});
    }
    cal_select(t.id, o.series_day, day);
    cal_replace_task(t, after, msg);
}

void AppWindow::cal_ask_scope(CalScopeKind kind, const TaskBlock& t, const Occurrence& o, D2D1_RECT_F place_at,
                              std::function<void()> one, std::function<void()> all) {
    cal_close_popovers();
    const std::string day = short_date(o.series_day, local_day_of(now_epoch()));
    cal_scope_.open = true;
    cal_scope_.kind = kind;
    cal_scope_.task_id = t.id;
    cal_scope_.title = W(t.title);
    cal_scope_.question = W(kind == CalScopeKind::Move ? "Move it only on " + day + ", or on every day it repeats?"
                          : kind == CalScopeKind::Resize ? "Change its length only on " + day + ", or on every day it repeats?"
                          : "Delete it only on " + day + ", or delete the whole repeating block?");
    cal_scope_.place_at = place_at;
    cal_scope_.one = std::move(one);
    cal_scope_.all = std::move(all);
    request_redraw();
}

void AppWindow::cal_delete_selected(D2D1_RECT_F place_at) {
    const CalItem* it = cal_has_sel_ ? cal_find_item(cal_sel_) : nullptr;
    if (!it) return;
    const TaskBlock t = tasks_[it->task];
    const Occurrence o = it->o;
    auto whole = [this, t]() {
        cal_clear_selection();
        delete_with_undo(W(t.title) + L" deleted",
            [this, id = t.id]() { db_.delete_task(id); reload_cache(); },
            [this, t]() { db_.upsert_task(t); reload_cache(); });
    };
    if (!task_is_repeating(t)) { whole(); return; }
    cal_ask_scope(CalScopeKind::Delete, t, o, place_at, [this, t, o]() {
        TaskBlock after = t;
        const std::string series = day_key(o.series_day);
        std::erase_if(after.exceptions, [&](const TaskException& x) { return x.series_day == series; });
        after.exceptions.push_back(TaskException{series, true, {}, {}, 0});
        cal_clear_selection();
        cal_replace_task(t, after, W(t.title + " removed from " + short_date(o.series_day, local_day_of(now_epoch()))));
    }, whole);
}

void AppWindow::cal_quick_add_commit() {
    if (!cal_qa_.open) return;
    const std::string title = text::trim_ascii(PlatformWin::to_utf8(in_quick_title_));
    const std::string step = first_step(PlatformWin::to_utf8(in_quick_step_));
    if (title.empty() || step.empty()) { // Enter goes on to what is missing
        focused_field_ = title.empty() ? TextFieldId::QuickTitle : TextFieldId::QuickStep;
        caret_to_end();
        request_redraw();
        return;
    }
    const CalQuickAdd q = cal_qa_;
    TaskBlock t{};
    t.id = SqliteStore::generate_id("t");
    t.title = title;
    t.tiny_action = step;
    t.start_time = hhmm_of(q.start);
    t.duration_minutes = std::max(5, q.end - q.start);
    t.end_time = SchedulerEngine::compute_end_hhmm(t.start_time, t.duration_minutes);
    t.start_date = day_key(q.day);
    t.bucket = static_cast<LifeBucket>(std::clamp(q.bucket, 0, 2));
    t.strictness = (q.bucket == 0) ? Strictness::L2_Focused : Strictness::L1_Gentle;
    t.pad = settings_.default_pad;
    t.pad.seed = PadSynth::random_seed();
    db_.upsert_task(t);
    cal_close_popovers();
    in_quick_title_.clear();
    in_quick_step_.clear();
    reload_cache();
    cal_select(t.id, q.day, q.day);
}

// ----------------------------------------------------------------------------
// Page
// ----------------------------------------------------------------------------

float AppWindow::draw_page_schedule(D2D1_RECT_F view, float y) {
    const float y0 = y;
    const int64_t now_s = now_epoch();
    const int64_t today = local_day_of(now_s);

    const bool docked = (view.right - view.left) >= kDockMinW;
    y = draw_cal_toolbar(view, y, docked);

    int64_t first = 0;
    int n = 0;
    cal_visible_range(first, n);
    cal_first_ = first;
    cal_n_ = n;
    cal_ensure_items(first, n, now_s);
    // A selection whose day is gone (deleted, moved away, another range) is dropped
    if (cal_has_sel_ && !cal_find_item(cal_sel_)) cal_has_sel_ = false;

    const float bottom = std::max(y + 160.0f, view.bottom);
    const D2D1_RECT_F card = D2D1::RectF(view.left, y, docked ? (view.right - kPanelW - kGapCard) : view.right, bottom);
    cal_event_hits_.clear();
    cal_col_hits_.clear();
    if (cal_view_ == 2) {
        draw_cal_month(card, first, today, now_s);
    } else {
        draw_card(card);
        draw_cal_grid(card, first, n, today, now_s);
    }

    // Empty range: say so over the grid (a month counts only its own days)
    bool any = false;
    int am = 0, ay = 0, ad = 0;
    civil_from_days(cal_anchor_ == kNoDay ? today : cal_anchor_, ay, am, ad);
    for (int i = 0; i < n && !any; ++i) {
        if (cal_items_[static_cast<size_t>(i)].empty()) continue;
        if (cal_view_ == 2) {
            int y2 = 0, m2 = 0, d2 = 0;
            civil_from_days(first + i, y2, m2, d2);
            if (m2 != am || y2 != ay) continue;
        }
        any = true;
    }
    if (!any && cal_drag_.mode == CalDragMode::None && !cal_qa_.open) draw_cal_empty(card);

    cal_panel_overlay_ = !docked;
    if (docked) {
        draw_cal_panel(D2D1::RectF(card.right + kGapCard, y, view.right, bottom), false, first, n, today);
    } else if (cal_overview_open_ || cal_has_sel_) {
        // Floats on the right, or on the left when the selected day sits under it
        const float pw = std::min(kPanelW, card.right - card.left);
        float left = card.right - pw;
        if (cal_has_sel_ && cal_view_ == 1) {
            for (const auto& [r, di] : cal_col_hits_) {
                if (first + di == cal_sel_.day && (r.left + r.right) * 0.5f > left) { left = card.left + kHourColW; break; }
            }
        }
        draw_cal_panel(D2D1::RectF(left, card.top, left + pw, card.bottom), true, first, n, today);
    } else {
        cal_panel_rect_ = D2D1::RectF(0, 0, 0, 0);
    }
    // The calendar scrolls itself; the page never does
    return y0 + view.bottom - view.top;
}

// The page title, moving through the calendar, its views and what can be added: on one line, or on two.
float AppWindow::draw_cal_toolbar(D2D1_RECT_F view, float y, bool docked) {
    const int64_t today = local_day_of(now_epoch());
    if (cal_range_view_ != cal_view_ || cal_range_anchor_ != cal_anchor_ || cal_range_today_ != today) {
        cal_range_view_ = cal_view_;
        cal_range_anchor_ = cal_anchor_;
        cal_range_today_ = today;
        cal_range_label_cache_ = cal_range_label();
        cal_range_label_w_ = measure_text_w(cal_range_label_cache_, fmt_nav_bold_.Get());
    }
    constexpr float kStepW = 32.0f, kTodayW = 62.0f, kViewW = 178.0f;
    const float title_w = measure_text_w(L"Schedule", fmt_page_.Get()), range_w = cal_range_label_w_ + 38.0f, nav_w = kStepW * 2.0f + kTodayW + 8.0f + range_w;
    const float habit_w = button_w(L"New Habit…"), block_w = button_w(L"New Block…"), add_w = habit_w + kGapTight + block_w;
    const float over_w = docked ? 0.0f : button_w(L"Overview") + kGapTight;
    const bool one_line = title_w + 32.0f + nav_w + kGapPart + kViewW + over_w + kGapTight + add_w <= view.right - view.left;

    draw_cap(L"Schedule", view.left, y + 6.0f, view.right, fmt_page_.Get(), kTextPrimary);
    draw_button(D2D1::RectF(view.right - add_w, y, view.right - add_w + habit_w, y + kButtonH), L"New Habit…", "sc_nh", kBtn, [this]() { open_modal(ModalKind::NewHabit); });
    draw_button(D2D1::RectF(view.right - block_w, y, view.right, y + kButtonH), L"New Block…", "sc_nb", kBtnPrimary, [this]() { open_modal(ModalKind::NewBlock); });
    if (!one_line) y += kPageHeaderH + kGapPart;

    float x = one_line ? view.left + title_w + 32.0f : view.left;
    fill_rrect(D2D1::RectF(x, y, x + kStepW * 2.0f + kTodayW, y + kButtonH), kCtlRadius, kSegTrack);
    draw_button(D2D1::RectF(x, y, x + kStepW, y + kButtonH), L"‹", "cal_prev", kBtnQuiet, [this]() { cal_step(-1); });
    x += kStepW;
    draw_button(D2D1::RectF(x, y, x + kTodayW, y + kButtonH), L"Today", "cal_today", kBtnQuiet, [this]() { cal_go_today(); });
    x += kTodayW;
    draw_button(D2D1::RectF(x, y, x + kStepW, y + kButtonH), L"›", "cal_next", kBtnQuiet, [this]() { cal_step(1); });
    x += kStepW + 8.0f;

    // The range opens a mini month to jump to any day
    const D2D1_RECT_F tr = D2D1::RectF(x, y, x + range_w, y + kButtonH);
    fill_rrect(tr, kCtlRadius, kSegTrack);
    draw_button(tr, L"", "cal_rng", kBtnQuiet, [this, tr]() {
        open_mini_month(MiniMonthTarget::CalendarRange, cal_anchor_ == kNoDay ? local_day_of(now_epoch()) : cal_anchor_, tr);
    });
    draw_mid(cal_range_label_cache_, x + 8.0f, y + kButtonH * 0.5f, tr.right, fmt_nav_bold_.Get(), kTextPrimary);
    draw_mid(L"▾", tr.right - 24.0f, y + kButtonH * 0.5f, tr.right - 6.0f, fmt_small_mid_.Get(), kTextSecondary);
    if (mm_.open && mm_.target == MiniMonthTarget::CalendarRange) mm_.anchor = tr;

    float rx = one_line ? view.right - add_w - kGapTight : view.right;
    if (!one_line && nav_w + kGapItem + kViewW + over_w > view.right - view.left) { // the smallest window
        y += kButtonH + kGapTight;
        rx = view.left + kViewW + over_w;
    }
    if (!docked) {
        const bool open = cal_overview_open_ || cal_has_sel_;
        draw_button(D2D1::RectF(rx - over_w + kGapTight, y, rx, y + kButtonH), L"Overview", "cal_ov", open ? kBtnOn : kBtn, [this, open]() {
            cal_overview_open_ = !open;
            cal_has_sel_ = false;
            cal_panel_scroll_ = 0.0f;
            request_redraw();
        });
        rx -= over_w;
    }
    draw_segmented(D2D1::RectF(rx - kViewW, y, rx, y + kButtonH), {L"Day", L"Week", L"Month"}, cal_view_, "cal_v", [this](int v) { cal_set_view(v); });
    return y + kPageHeaderH + kGapPart;
}

// ----------------------------------------------------------------------------
// Day and Week: the time grid
// ----------------------------------------------------------------------------

void AppWindow::draw_strike(std::wstring_view s, float l, float y, float r, IDWriteTextFormat* fmt, D2D1_COLOR_F col) {
    const float size = fmt->GetFontSize(), px = 96.0f / dpi_;
    const float thick = std::max(px, std::round(1.0f / px) * px) * 2.0f;
    const float at = std::round((y + std::round(size * 0.7f) - size * 0.25f - thick * 0.5f) / px) * px; // through the middle of the small letters, on whole pixels
    // A title cut short ends at its "…", before the room it has
    float w = 0.0f;
    if (const auto* e = r > l ? text_cache_.lookup_or_create(dwrite_.Get(), fmt, s, r - l, size * 2.0f, dpi_) : nullptr) {
        for (const auto& run : e->runs) {
            float end = run.x;
            for (const float a : run.advances) end += a;
            w = std::max(w, end);
        }
        if (e->use_fallback) w = e->width_inc_ws;
    }
    brush_->SetColor(col);
    dc_->FillRectangle(D2D1::RectF(l, at, std::min(l + std::ceil(w), r), at + thick), brush_.Get());
}

void AppWindow::draw_cal_event(D2D1_RECT_F r, const CalItem& it, int64_t today, int64_t now_s, bool selected,
                               bool dragging, const std::wstring& drag_label) {
    const TaskBlock& t = tasks_[it.task];
    const auto& sess = sched_.session();
    const bool active = sess.active && sess.task_id == t.id && it.o.day == today;
    const bool past = !active && !dragging && (it.o.start_epoch_s + static_cast<int64_t>(it.o.duration_min) * 60) < now_s;
    const bool hover = !dragging && cal_drag_.mode == CalDragMode::None && pt_in_rect(mouse_x_, mouse_y_, r) && pt_in_rect(mouse_x_, mouse_y_, cal_body_clip_);
    const bool done = it.done && !active; // finished early fades like one gone by
    const float p = event_strength(past || done, active) + (hover ? 0.10f : 0.0f);
    const D2D1_COLOR_F c = bucket_color(t.bucket);
    fill_rrect(r, kCtlRadius, dragging ? mix_over_base(c, p) : D2D1_COLOR_F{c.r, c.g, c.b, p}); // a dragged one covers what it passes
    if (selected || dragging) {
        brush_->SetColor(kFocusRing);
        dc_->DrawRoundedRectangle(inset_rrect(r, kCtlRadius, 1.5f), brush_.Get(), 1.5f);
    }

    const float h = r.bottom - r.top, l = r.left + 8.0f, tr = r.right - 6.0f;
    const D2D1_COLOR_F name_col = done ? kTextMuted : past ? kTextSecondary : kTextPrimary, span_col = done ? kTextMuted : kTextSecondary;
    const auto draw_name = [&](float y) {
        draw_cap(it.title_w, l, y, tr, fmt_label_.Get(), name_col);
        if (done) draw_strike(it.title_w, l, y, tr, fmt_label_.Get(), name_col);
    };
    const std::wstring& span = drag_label.empty() ? it.span_w : drag_label;
    if (cal_view_ == 0) {
        // A day has the width for all of it on one line
        const float y = r.top + std::min(13.0f, (h - kCap13) * 0.5f), name_w = std::ceil(measure_text_w(it.title_w, fmt_label_.Get()));
        draw_name(y);
        const float sx = l + name_w + 10.0f;
        draw_cap(span, sx, y, tr, fmt_small_.Get(), span_col);
        if (active) draw_cap(L"Active", sx + std::ceil(measure_text_w(span, fmt_small_.Get())) + 10.0f, y, tr, fmt_small_.Get(), kAccent);
        return;
    }
    if (h < 34.0f) {
        draw_name((r.top + r.bottom - kCap13) * 0.5f);
        return;
    }
    draw_name(r.top + 7.0f);
    const bool fits = measure_text_w(span, fmt_small_.Get()) <= tr - l;
    draw_cap(fits || !drag_label.empty() ? span : it.start_w, l, r.top + 23.0f, tr, fmt_small_.Get(), span_col);
}

void AppWindow::draw_cal_grid(D2D1_RECT_F card, int64_t first, int n, int64_t today, int64_t now_s) {
    const float H = (cal_view_ == 0) ? 62.0f : 48.0f, kLeastH = (cal_view_ == 0) ? 30.0f : 22.0f;
    cal_hour_h_ = H;
    const float hb = card.top + kCalHeadH;
    const float cols_l = card.left + kHourColW;
    const float cols_r = card.right - kCalRight;
    const float col_w = (cols_r - cols_l) / static_cast<float>(n);

    // Day header (stays put while the hours scroll). Narrow columns all use two letters ("Mo 14"), then the date alone.
    draw_line(card.left, card.right, hb - 1.0f);
    const auto day_name = [&](int64_t d, int set) {
        int yy = 0, mm = 0, dd = 0;
        civil_from_days(d, yy, mm, dd);
        const wchar_t* num = kDayNums[std::clamp(dd, 0, 31)];
        return set < 0 ? std::wstring(num) : std::wstring(kWdLabels[set][weekday_of(d) % 7]) + L" " + num;
    };
    int name_set = 0;
    for (const int next : {2, -1}) {
        const bool fits = std::all_of(kDayOffsets, kDayOffsets + n, [&](int i) { return measure_text_w(day_name(first + i, name_set), fmt_nav_bold_.Get()) <= col_w - 8.0f; });
        if (fits) break;
        name_set = next;
    }
    for (int i = 0; i < n; ++i) {
        const bool is_today = first + i == today;
        const float cl = cols_l + col_w * static_cast<float>(i);
        const std::wstring name = day_name(first + i, name_set);
        const D2D1_COLOR_F col = is_today ? kAccent : kTextSecondary;
        if (n == 1) draw_mid(name, cl + 10.0f, card.top + kCalHeadH * 0.5f, cols_r, fmt_nav_bold_.Get(), col);
        else draw_mid(name, cl, card.top + kCalHeadH * 0.5f, cl + col_w, is_today ? fmt_body_bold_mid_.Get() : fmt_body_mid_.Get(), col);
    }

    cal_body_clip_ = D2D1::RectF(card.left, hb, card.right, card.bottom);
    cal_viewport_h_ = std::max(1.0f, cal_body_clip_.bottom - cal_body_clip_.top);
    cal_content_h_ = 24.0f * H;
    const float max_scroll = std::max(0.0f, cal_content_h_ - cal_viewport_h_);

    // A new range opens at its first block (30 min before), else at 08:00
    if (cal_view_ != cal_scroll_view_ || first != cal_scroll_first_) {
        cal_scroll_view_ = cal_view_;
        cal_scroll_first_ = first;
        int m = 8 * 60;
        bool found = false;
        for (const auto& day : cal_items_) {
            for (const auto& it : day) {
                m = found ? std::min(m, it.o.start_min) : it.o.start_min;
                found = true;
            }
        }
        if (found) m -= 30;
        cal_scroll_y_ = cal_scroll_target_ = std::clamp(static_cast<float>(m) / 60.0f * H, 0.0f, max_scroll);
    }
    if (cal_reveal_min_ >= 0) {
        const float ey = static_cast<float>(cal_reveal_min_) / 60.0f * H;
        if (ey < cal_scroll_y_ || ey + 40.0f > cal_scroll_y_ + cal_viewport_h_) {
            cal_scroll_y_ = cal_scroll_target_ = std::clamp(ey - 60.0f, 0.0f, max_scroll);
        }
        cal_reveal_min_ = -1;
    }
    const float top = hb - cal_scroll_y_;
    cal_body_top_ = top;
    const float vis_top = cal_body_clip_.top, vis_bot = cal_body_clip_.bottom;

    dc_->PushAxisAlignedClip(cal_body_clip_, D2D1_ANTIALIAS_MODE_ALIASED);
    const bool any_today = today >= first && today < first + n;
    if (any_today && n > 1) {
        const float cl = cols_l + col_w * static_cast<float>(today - first);
        brush_->SetColor(rgba(143, 192, 242, 0.06f));
        dc_->FillRectangle(D2D1::RectF(cl, vis_top, cl + col_w, vis_bot), brush_.Get());
    }
    for (int h = 1; h < 24; ++h) {
        const float ly = top + static_cast<float>(h) * H;
        if (ly > vis_top && ly < vis_bot) draw_line(card.left, card.right, ly);
    }
    brush_->SetColor(kLine);
    for (int i = 0; i < n; ++i) {
        const float lx = std::floor(cols_l + col_w * static_cast<float>(i));
        dc_->FillRectangle(D2D1::RectF(lx, vis_top, lx + 96.0f / dpi_, vis_bot), brush_.Get());
    }
    const int nm = local_minute_now(now_s);
    for (int h = 0; h < 24; ++h) {
        const float ly = top + static_cast<float>(h) * H;
        const float mid = std::abs(ly - vis_top) < 8.0f ? vis_top + 12.0f : ly; // whole, under the header
        if (mid - 7.0f >= vis_top && mid + 7.0f <= vis_bot) draw_mid(kHourLabels[h], card.left, mid, cols_l - 8.0f, fmt_small_right_.Get(), kTextSecondary);
    }

    const auto event_rect = [&](const CalItem& it, float cl, float cr) {
        const float s = static_cast<float>(it.o.start_min);
        const float e = static_cast<float>(item_end(it));
        const float t0 = top + s / 60.0f * H;
        const float hgt = std::max((e - s) / 60.0f * H - 2.0f, kLeastH);
        const float w = (cr - cl - 6.0f) / static_cast<float>(std::max(1, it.lanes));
        const float l = cl + 4.0f + w * static_cast<float>(it.lane), r = l + w - 1.0f;
        return D2D1::RectF(std::floor(l), std::floor(t0) + 1.0f, std::floor(std::max(l + 10.0f, r)), std::floor(t0 + hgt) + 1.0f);
    };
    const auto clipped = [&](D2D1_RECT_F r) {
        return D2D1::RectF(std::max(r.left, cal_body_clip_.left), std::max(r.top, cal_body_clip_.top),
                           std::min(r.right, cal_body_clip_.right), std::min(r.bottom, cal_body_clip_.bottom));
    };
    const bool dragging_block = cal_drag_.moved && (cal_drag_.mode == CalDragMode::Move || cal_drag_.mode == CalDragMode::Resize);
    const auto is_dragged = [&](const CalItem& it) {
        return dragging_block && tasks_[it.task].id == cal_drag_.task_id && it.o.series_day == cal_drag_.o.series_day &&
               it.o.day == cal_drag_.o.day;
    };

    const CalItem* selected = nullptr;
    CalEventHit sel{};
    for (int i = 0; i < n; ++i) {
        const float cl = cols_l + col_w * static_cast<float>(i), cr = cl + col_w;
        cal_col_hits_.push_back({clipped(D2D1::RectF(cl, vis_top, cr, vis_bot)), i});
        const auto& items = cal_items_[static_cast<size_t>(i)];
        for (size_t k = 0; k < items.size(); ++k) {
            const CalItem& it = items[k];
            if (is_dragged(it)) continue;
            const D2D1_RECT_F r = event_rect(it, cl, cr);
            if (r.bottom < vis_top || r.top > vis_bot) continue;
            const CalEventHit hit{clipped(r), r, i, static_cast<int>(k)};
            if (cal_has_sel_ && tasks_[it.task].id == cal_sel_.task_id && it.o.series_day == cal_sel_.series_day && it.o.day == cal_sel_.day) {
                selected = &it; // drawn last, on top
                sel = hit;
                continue;
            }
            draw_cal_event(r, it, today, now_s, false, false, {});
            cal_event_hits_.push_back(hit);
        }
    }
    if (selected) {
        draw_cal_event(sel.full, *selected, today, now_s, true, false, {});
        cal_event_hits_.push_back(sel);
    }

    // Now: a line across today's column
    if (any_today) {
        const float cl = cols_l + col_w * static_cast<float>(today - first), ly = std::floor(top + static_cast<float>(nm) / 60.0f * H);
        brush_->SetColor(kAccent);
        dc_->FillRectangle(D2D1::RectF(cl, ly - 1.0f, cl + col_w, ly + 1.0f), brush_.Get());
    }

    // A block being added: dashed, with its span
    const auto draw_ghost = [&](int day_idx, int s, int e) {
        if (day_idx < 0 || day_idx >= n) return;
        const float cl = cols_l + col_w * static_cast<float>(day_idx);
        const float t0 = std::floor(top + static_cast<float>(s) / 60.0f * H);
        const float hgt = std::max(static_cast<float>(e - s) / 60.0f * H - 2.0f, kLeastH);
        const D2D1_RECT_F g = D2D1::RectF(std::floor(cl + 2.0f), t0, std::floor(cl + col_w - 2.0f), std::floor(t0 + hgt));
        if (!dash_stroke_) {
            d2d_factory_->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT,
                                                                        D2D1_LINE_JOIN_ROUND, 10.0f, D2D1_DASH_STYLE_DASH),
                                            nullptr, 0, dash_stroke_.GetAddressOf());
        }
        fill_rrect(g, kCtlRadius, rgba(143, 192, 242, 0.12f));
        brush_->SetColor(kFocusRing);
        dc_->DrawRoundedRectangle(inset_rrect(g, kCtlRadius, 1.0f), brush_.Get(), 1.0f, dash_stroke_.Get());
        draw_mid(W(hhmm_of(s) + " – " + hhmm_of(e)), g.left + 8.0f, g.top + 11.0f, g.right - 6.0f, fmt_label_.Get(), kTextPrimary);
        cal_qa_.ghost = g;
    };
    if (cal_drag_.mode == CalDragMode::Create && cal_drag_.moved) {
        draw_ghost(cal_drag_.day_idx, cal_drag_.new_start, cal_drag_.new_end);
    } else if (cal_qa_.open) {
        draw_ghost(static_cast<int>(cal_qa_.day - first), cal_qa_.start, cal_qa_.end);
    }

    // The block being moved or resized, where it would land
    if (dragging_block) {
        const CalItem* src = nullptr;
        const int di = cal_drag_.day_idx;
        if (di >= 0 && di < static_cast<int>(cal_items_.size())) {
            for (const auto& it : cal_items_[static_cast<size_t>(di)]) {
                if (tasks_[it.task].id == cal_drag_.task_id && it.o.series_day == cal_drag_.o.series_day) { src = &it; break; }
            }
        }
        if (src) {
            CalItem shown = *src;
            shown.o.start_min = cal_drag_.new_start;
            shown.o.duration_min = cal_drag_.new_dur;
            shown.lane = 0;
            shown.lanes = 1;
            const int target = (cal_drag_.mode == CalDragMode::Move) ? static_cast<int>(cal_drag_.new_day - first) : di;
            const float cl = cols_l + col_w * static_cast<float>(std::clamp(target, 0, n - 1));
            const D2D1_RECT_F r = event_rect(shown, cl, cl + col_w);
            draw_cal_event(r, shown, today, now_s, false, true, W(span_text(cal_drag_.new_start, cal_drag_.new_dur)));
            cal_scope_.place_at = cal_scope_.open ? cal_scope_.place_at : r;
        }
    }
    dc_->PopAxisAlignedClip();

    if (cal_content_h_ > cal_viewport_h_ + 2.0f) {
        cal_scroll_track_ = D2D1::RectF(card.right - 9.0f, hb + 4.0f, card.right - 4.0f, card.bottom - 4.0f);
        draw_scroll_thumb(cal_scroll_track_, cal_scroll_y_, cal_content_h_, cal_viewport_h_, 24.0f, dragging_cal_scrollbar_);
    } else {
        cal_scroll_track_ = D2D1::RectF(0, 0, 0, 0);
    }
}

// ----------------------------------------------------------------------------
// Month
// ----------------------------------------------------------------------------

namespace {

// Day `i` of the 42 shown, Monday first, below the weekday names.
D2D1_RECT_F month_cell(D2D1_RECT_F card, int i) noexcept {
    const float cw = (card.right - card.left) / 7.0f, ch = (card.bottom - card.top - kCalHeadH) / 6.0f;
    const float x = card.left + cw * static_cast<float>(i % 7), y = card.top + kCalHeadH + ch * static_cast<float>(i / 7);
    return D2D1::RectF(std::floor(x), std::floor(y), std::floor(x + cw), std::floor(y + ch));
}

} // namespace

void AppWindow::draw_cal_month(D2D1_RECT_F card, int64_t first, int64_t today, int64_t now_s) {
    cal_body_clip_ = D2D1::RectF(0, 0, 0, 0);
    cal_scroll_track_ = D2D1::RectF(0, 0, 0, 0);
    cal_content_h_ = 0.0f;
    cal_viewport_h_ = 0.0f;

    bool any_cell_hover = false;
    if (!hover_anim_.empty()) {
        char id[24]{};
        for (int i = 0; i < 42; ++i) {
            std::snprintf(id, sizeof(id), "mc_%d", i);
            if (hover_amount(hash_cstr(id)) > 0.01f) { any_cell_hover = true; break; }
        }
    }

    if (!any_cell_hover && page_anim_ >= 0.999f && backdrop_bmp_) {
        CalMonthKey cur{};
        cur.valid = true;
        cur.w_px = swap_w_;
        cur.h_px = swap_h_;
        cur.left = card.left;
        cur.top = card.top;
        cur.right = card.right;
        cur.bottom = card.bottom;
        cur.data_gen = data_gen_;
        cur.first = first;
        cur.today = today;
        cur.anchor = cal_anchor_;
        cur.clock_min = now_s / 60;
        cur.dpi = dpi_;
        cur.off_duty = settings_.off_duty;

        if (cal_month_bmp_ && cal_month_key_.valid && cur == cal_month_key_) {
            dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
            dc_->DrawBitmap(cal_month_bmp_.Get(), cal_month_bmp_dip_, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);

            char id[24]{};
            for (int i = 0; i < 42; ++i) {
                std::snprintf(id, sizeof(id), "mc_%d", i);
                const D2D1_RECT_F hit = clip_hit_rect(month_cell(card, i));
                if (hit.right > hit.left) {
                    buttons_.push_back(HitButton{hit, hash_cstr(id), [this, d = first + i]() { cal_anchor_ = d; cal_set_view(0); }, true});
                }
            }
            return;
        }
        cal_month_pending_bake_ = true;
        cal_month_pending_key_ = cur;
        cal_month_pending_card_ = card;
        cal_month_pending_now_s_ = now_s;
    }

    draw_card(card);
    draw_cal_month_direct(card, first, today, now_s, /*register_hits=*/true);
}

void AppWindow::bake_cal_month_cache() {
    cal_month_pending_bake_ = false;
    if (!dc_ || !backdrop_bmp_ || !target_bmp_ || swap_w_ == 0 || swap_h_ == 0) return;

    const D2D1_RECT_F card = cal_month_pending_card_;
    const float scale = dpi_ / 96.0f;
    const float inv_scale = 96.0f / dpi_;
    const int32_t px0 = std::clamp(static_cast<int32_t>(std::floor(card.left * scale)), 0, static_cast<int32_t>(swap_w_));
    const int32_t py0 = std::clamp(static_cast<int32_t>(std::floor(card.top * scale)), 0, static_cast<int32_t>(swap_h_));
    const int32_t px1 = std::clamp(static_cast<int32_t>(std::ceil(card.right * scale)), px0, static_cast<int32_t>(swap_w_));
    const int32_t py1 = std::clamp(static_cast<int32_t>(std::ceil(card.bottom * scale)), py0, static_cast<int32_t>(swap_h_));
    const UINT32 bw = static_cast<UINT32>(std::max<int32_t>(0, px1 - px0));
    const UINT32 bh = static_cast<UINT32>(std::max<int32_t>(0, py1 - py0));
    if (bw == 0 || bh == 0) return;

    if (!cal_month_bmp_ || cal_month_bmp_->GetPixelSize().width != bw || cal_month_bmp_->GetPixelSize().height != bh) {
        cal_month_bmp_.Reset();
        const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
            dpi_, dpi_);
        if (FAILED(dc_->CreateBitmap(D2D1::SizeU(bw, bh), nullptr, 0, &props, cal_month_bmp_.GetAddressOf()))) return;
    }

    const D2D1_POINT_2U dst_pt{0, 0};
    const D2D1_RECT_U src_rc{static_cast<UINT32>(px0), static_cast<UINT32>(py0), static_cast<UINT32>(px1), static_cast<UINT32>(py1)};
    if (FAILED(cal_month_bmp_->CopyFromBitmap(&dst_pt, backdrop_bmp_.Get(), &src_rc))) return;

    const float ox_dip = static_cast<float>(px0) * inv_scale;
    const float oy_dip = static_cast<float>(py0) * inv_scale;
    dc_->SetTarget(cal_month_bmp_.Get());
    dc_->BeginDraw();
    dc_->SetTransform(D2D1::Matrix3x2F::Translation(-ox_dip, -oy_dip));
    draw_card(card);
    draw_cal_month_direct(card, cal_month_pending_key_.first, cal_month_pending_key_.today, cal_month_pending_now_s_, /*register_hits=*/false);
    dc_->SetTransform(D2D1::Matrix3x2F::Identity());
    const HRESULT hr = dc_->EndDraw();
    dc_->SetTarget(target_bmp_.Get());
    if (SUCCEEDED(hr)) {
        cal_month_key_ = cal_month_pending_key_;
        cal_month_bmp_dip_ = D2D1::RectF(ox_dip, oy_dip, static_cast<float>(px1) * inv_scale, static_cast<float>(py1) * inv_scale);
    } else {
        cal_month_key_.valid = false;
    }
}

void AppWindow::draw_cal_month_direct(D2D1_RECT_F card, int64_t first, int64_t today, int64_t now_s, bool register_hits) {
    int ay = 0, am = 0, ad = 0;
    civil_from_days(cal_anchor_ == kNoDay ? today : cal_anchor_, ay, am, ad);
    constexpr float kLineH = 18.0f, kNumH = 26.0f;
    const D2D1_RECT_F c0 = month_cell(card, 0);
    // Lines that fit under the day number. When a day has more, the last line says how many,
    // or, with room for one line only, "+N" ends it.
    const int max_items = std::max(1, static_cast<int>(std::floor((c0.bottom - c0.top - kNumH - 4.0f) / kLineH)));
    const float px = 96.0f / dpi_;

    for (int col = 0; col < 7; ++col) {
        const D2D1_RECT_F c = month_cell(card, col);
        draw_mid(kWdLabels[0][kWeekOrder[col]], c.left + 10.0f, card.top + kCalHeadH * 0.5f, c.right, fmt_nav_.Get(), kTextSecondary);
        if (col == 0) continue;
        brush_->SetColor(kLine);
        dc_->FillRectangle(D2D1::RectF(c.left, card.top + kCalHeadH, c.left + px, card.bottom), brush_.Get());
    }
    char id[24]{};
    for (int i = 0; i < 42; ++i) {
        const int64_t d = first + i;
        const D2D1_RECT_F c = month_cell(card, i);
        int yy = 0, mm = 0, dd = 0;
        civil_from_days(d, yy, mm, dd);
        const bool in_month = mm == am && yy == ay, is_today = d == today;
        if (i % 7 == 0) draw_line(card.left, card.right, c.top);
        std::snprintf(id, sizeof(id), "mc_%d", i);
        const uint64_t hk = hash_cstr(id);
        const float hv = hover_amount(hk);
        if (is_today || hv > 0.01f) {
            brush_->SetColor(is_today ? kRowOn : rgba(255, 255, 255, 0.04f * hv));
            dc_->FillRectangle(c, brush_.Get());
        }
        if (register_hits) {
            const D2D1_RECT_F hit = clip_hit_rect(c);
            if (hit.right > hit.left) buttons_.push_back(HitButton{hit, hk, [this, d]() { cal_anchor_ = d; cal_set_view(0); }, true});
        }
        const float l = c.left + 8.0f, r = c.right - 6.0f;
        draw_mid(kDayNums[std::clamp(dd, 0, 31)], l, c.top + 16.0f, r, is_today ? fmt_nav_bold_.Get() : fmt_nav_.Get(), is_today ? kAccent : in_month ? kTextPrimary : kTextMuted);

        const auto& items = cal_items_[static_cast<size_t>(i)];
        const int total = static_cast<int>(items.size());
        const bool one_line = max_items == 1 && total > 1;
        const int shown = one_line ? 1 : total > max_items ? max_items - 1 : total;
        float mid = c.top + kNumH + kLineH * 0.5f;
        for (int k = 0; k < shown; ++k) {
            const CalItem& it = items[static_cast<size_t>(k)];
            const bool past = (it.o.start_epoch_s + static_cast<int64_t>(it.o.duration_min) * 60) < now_s;
            brush_->SetColor(bucket_color(tasks_[it.task].bucket));
            dc_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(l + 3.5f, mid), 3.5f, 3.5f), brush_.Get());
            const float tr = one_line ? r - 22.0f : r;
            draw_mid(it.title_w, l + 12.0f, mid, tr, fmt_small_.Get(), it.done ? kTextMuted : past || !in_month ? kTextSecondary : kTextPrimary);
            if (it.done) draw_strike(it.title_w, l + 12.0f, mid - kCap13 * 0.5f, tr, fmt_small_.Get(), kTextMuted);
            if (one_line) draw_mid(L"+" + std::to_wstring(total - 1), r - 22.0f, mid, r, fmt_small_right_.Get(), kTextSecondary);
            mid += kLineH;
        }
        if (!one_line && total > shown) draw_mid(std::to_wstring(total - shown) + L" more", l, mid, r, fmt_small_.Get(), kTextSecondary);
    }
}

void AppWindow::draw_cal_empty(D2D1_RECT_F card) {
    const int64_t today = local_day_of(now_epoch());
    const int64_t a = (cal_anchor_ == kNoDay) ? today : cal_anchor_;
    const wchar_t* when = cal_view_ == 0 ? (a == today ? L"today" : L"on this day")
                        : (cal_view_ == 1 ? L"this week" : L"this month");
    const float pw = std::min(380.0f, card.right - card.left - 32.0f);
    constexpr float ph = kGapCard * 2.0f + kEmptyH;
    const float px = std::floor((card.left + card.right - pw) * 0.5f), py = std::floor((card.top + kCalHeadH + card.bottom - ph) * 0.5f);
    const D2D1_RECT_F p = D2D1::RectF(px, py, px + pw, py + ph);
    draw_panel(p);
    const D2D1_RECT_F hit = clip_hit_rect(p);
    if (hit.right > hit.left) buttons_.push_back(HitButton{hit, hash_id("cal_empty_eat", 13), []() {}, true});
    draw_empty(px + kGapCard, py + kGapCard, p.right - kGapPart, std::wstring(L"No blocks ") + when, L"Create a time block to receive an on-time reminder.",
               L"New Block…", "cal_empty_new", [this]() { open_modal(ModalKind::NewBlock); });
}

// ----------------------------------------------------------------------------
// Side panel
// ----------------------------------------------------------------------------

void AppWindow::draw_cal_panel(D2D1_RECT_F r, bool overlay, int64_t first, int n, int64_t today) {
    const float before = cal_panel_content_h_;
    if (overlay) { // one opaque card, as tall as what is in it
        if (before > 0.0f) r.bottom = std::min(r.bottom, r.top + before);
        draw_panel(r);
        const D2D1_RECT_F hit = clip_hit_rect(r);
        if (hit.right > hit.left) buttons_.push_back(HitButton{hit, hash_id("cal_panel_eat", 13), []() {}, true});
    }
    cal_panel_rect_ = r;
    cal_panel_view_h_ = std::max(1.0f, r.bottom - r.top);
    cal_panel_scroll_ = std::clamp(cal_panel_scroll_, 0.0f, std::max(0.0f, cal_panel_content_h_ - cal_panel_view_h_));

    // Its cards scroll; their hit areas are clipped to it like a dialog body
    dc_->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
    const D2D1_RECT_F saved_clip = modal_body_clip_;
    const bool saved_flag = modal_clipping_hits_;
    modal_body_clip_ = D2D1::RectF(std::max(r.left, content_clip_.left), std::max(r.top, content_clip_.top),
                                   std::min(r.right, content_clip_.right), std::min(r.bottom, content_clip_.bottom));
    modal_clipping_hits_ = true;

    const float start = r.top - cal_panel_scroll_;
    float y = start;
    const D2D1_RECT_F at = D2D1::RectF(r.left, y, r.right, y);
    if (const CalItem* sel = cal_has_sel_ ? cal_find_item(cal_sel_) : nullptr) {
        y = draw_cal_details_card(at, *sel, today, overlay);
    } else {
        y = draw_cal_planned_card(at, first, n, overlay) + (overlay ? 0.0f : kGapCard);
        y = draw_cal_habits_card(D2D1::RectF(r.left, y, r.right, y), overlay);
    }
    cal_panel_content_h_ = y - start;
    if (overlay && std::abs(cal_panel_content_h_ - before) > 0.5f) request_redraw();

    modal_clipping_hits_ = saved_flag;
    modal_body_clip_ = saved_clip;
    dc_->PopAxisAlignedClip();
    if (cal_panel_content_h_ > cal_panel_view_h_ + 2.0f) {
        const float x = overlay ? r.right - 9.0f : r.right + 6.0f;
        draw_scroll_thumb(D2D1::RectF(x, r.top + 4.0f, x + 5.0f, r.bottom - 4.0f), cal_panel_scroll_, cal_panel_content_h_, cal_panel_view_h_, 24.0f, false);
    }
}

float AppWindow::draw_cal_planned_card(D2D1_RECT_F r, int64_t first, int n, bool bare) {
    const int64_t eff_anchor = (cal_anchor_ == kNoDay) ? local_day_of(now_epoch()) : cal_anchor_;
    if (cal_planned_gen_ != data_gen_ || cal_planned_first_ != first || cal_planned_n_ != n ||
        cal_planned_view_ != cal_view_ || cal_planned_anchor_ != eff_anchor) {
        cal_planned_gen_ = data_gen_;
        cal_planned_first_ = first;
        cal_planned_n_ = n;
        cal_planned_view_ = cal_view_;
        cal_planned_anchor_ = eff_anchor;
        cal_planned_totals_[0] = cal_planned_totals_[1] = cal_planned_totals_[2] = 0;
        int ay = 0, am = 0, ad = 0;
        civil_from_days(eff_anchor, ay, am, ad);
        for (int i = 0; i < n; ++i) {
            if (cal_view_ == 2) {
                int y = 0, m = 0, d = 0;
                civil_from_days(first + i, y, m, d);
                if (m != am || y != ay) continue;
            }
            for (const auto& it : cal_items_[static_cast<size_t>(i)]) {
                cal_planned_totals_[bucket_index(tasks_[it.task].bucket)] += it.o.duration_min;
            }
        }
        const int sum = cal_planned_totals_[0] + cal_planned_totals_[1] + cal_planned_totals_[2];
        cal_planned_sum_w_ = W(dur_text(sum));
        for (int b = 0; b < 3; ++b) cal_planned_w_[b] = W(dur_text(cal_planned_totals_[b]));
    }
    const int* totals = cal_planned_totals_;
    const int sum = totals[0] + totals[1] + totals[2];
    constexpr float kStep = kCap13 + kGapPart;
    const D2D1_RECT_F c = D2D1::RectF(r.left, r.top, r.right, r.top + kGapCard * 2.0f + kCap18 + kGapPart + (sum > 0 ? kStep * 3.0f - kGapPart : kCap13));
    if (!bare) draw_card(c);
    const float l = c.left + kGapCard, rr = c.right - kGapCard;
    float y = draw_cap(L"Planned", l, c.top + kGapCard, rr, fmt_h2_.Get(), kTextPrimary);
    if (sum > 0) draw_cap(cal_planned_sum_w_, l, y - kCap13, rr, fmt_small_right_.Get(), kTextSecondary);
    y += kGapPart;
    if (sum <= 0) {
        draw_cap(L"Nothing planned in this range.", l, y, rr, fmt_small_.Get(), kTextSecondary);
        return c.bottom;
    }
    static constexpr const wchar_t* names[3] = {L"Work", L"Hobby", L"Fun"};
    static constexpr LifeBucket buckets[3] = {LifeBucket::Work, LifeBucket::Hobby, LifeBucket::Fun};
    for (int b = 0; b < 3; ++b) {
        const float mid = y + kCap13 * 0.5f;
        draw_cap(names[b], l, y, l + 52.0f, fmt_small_.Get(), kTextSecondary);
        draw_bar(D2D1::RectF(l + 56.0f, mid - 3.0f, rr - 80.0f, mid + 3.0f), static_cast<float>(totals[b]) / static_cast<float>(sum), bucket_color(buckets[b]));
        draw_cap(cal_planned_w_[b], rr - 76.0f, y, rr, fmt_small_right_.Get(), kTextPrimary);
        y += kStep;
    }
    return c.bottom;
}

float AppWindow::draw_cal_habits_card(D2D1_RECT_F r, bool bare) {
    constexpr float kTrim = (kRowTwoH - kTwoLines) * 0.5f;
    const float body_h = habits_.empty() ? kEmptyH : static_cast<float>(habits_.size()) * kRowTwoH - kTrim * 2.0f;
    const D2D1_RECT_F c = D2D1::RectF(r.left, r.top, r.right, r.top + kGapCard * 2.0f + kCap18 + kGapPart + body_h);
    if (!bare) draw_card(c);
    const float l = c.left + kGapCard, rr = c.right - kGapCard;
    float y = draw_cap(L"Habits", l, c.top + kGapCard, rr, fmt_h2_.Get(), kTextPrimary) + kGapPart;
    if (habits_.empty()) {
        draw_empty(l, y, rr, L"No habits yet", L"Brief reminders at natural breaks.", L"New Habit…", "cal_hab_new", [this]() { open_modal(ModalKind::NewHabit); });
        return c.bottom;
    }
    y -= kTrim;
    for (size_t i = 0; i < habits_.size(); ++i) {
        const HabitTrigger& h = habits_[i];
        const float mid = y + kRowTwoH * 0.5f;
        if (i > 0) draw_line(l, rr, y);
        // The row opens the habit; its switch turns it on or off
        const std::string row_id = "cal_hab_" + h.id;
        const uint64_t hk = hash_cstr(row_id.c_str());
        const D2D1_RECT_F row = D2D1::RectF(l - kRowOverhang, y, rr + kRowOverhang, y + kRowTwoH), hit = clip_hit_rect(row);
        if (hit.right > hit.left) buttons_.push_back(HitButton{hit, hk, [this, h]() { open_edit_habit(h); }, true});
        if (const float hv = hover_amount(hk); hv > 0.01f) fill_rrect(row, kCtlRadius, rgba(255, 255, 255, 0.05f * hv));
        draw_two_lines(l, mid, rr - 56.0f, W(h.title), {}, kTextSecondary, W(trigger_type_label(h.trigger_type)));
        draw_switch(rr, mid, h.enabled, "cal_hsw_" + h.id, [this, h]() {
            HabitTrigger copy = h;
            copy.enabled = !copy.enabled;
            db_.upsert_habit(copy);
            reload_cache();
        });
        y += kRowTwoH;
    }
    return c.bottom;
}

float AppWindow::draw_cal_details_card(D2D1_RECT_F r, const CalItem& it, int64_t today, bool bare) {
    const TaskBlock& t = tasks_[it.task];
    const auto& sess = sched_.session();
    const bool active = sess.active && sess.task_id == t.id && it.o.day == today;
    const float l = r.left + kGapCard, rr = r.right - kGapCard;

    struct Row { const wchar_t* key; std::wstring value; const wchar_t* button = nullptr; bool undo = false; }; // a button under it, or an arrow beside it, takes it back
    std::vector<Row> rows;
    const int64_t off = it.o.day - today;
    const std::string when = off == 0 ? "Today" : off == 1 ? "Tomorrow" : off == -1 ? "Yesterday" : short_date(it.o.day, today);
    rows.push_back({L"When", W(when + ", " + span_text(it.o.start_min, it.o.duration_min))});
    if (it.done) rows.push_back({L"Status", L"Done", nullptr, !active});
    if (it.o.moved) {
        const int usual = std::max(0, minute_of_day(t.start_time));
        if (it.o.series_day == it.o.day) rows.push_back({L"Usually", W(span_text(usual, t.duration_minutes)), L"Restore"});
        else rows.push_back({L"Moved from", W(short_date(it.o.series_day, today) + ", " + hhmm_of(usual)), L"Restore"});
    }
    rows.push_back({L"Repeats", W(repeat_rule_label(t.repeat, task_first_day(t), today))});
    rows.push_back({L"Life bucket", W(bucket_label(t.bucket))});
    rows.push_back({L"Strictness", strict_word(t.strictness)});
    if (!t.description.empty()) rows.push_back({L"Description", W(t.description)});
    if (!t.tiny_action.empty()) rows.push_back({t.steps.empty() ? L"First step" : L"Steps", W(t.steps.empty() ? t.tiny_action : t.tiny_action + "\n" + t.steps)});
    if (!t.launch_target.empty()) rows.push_back({L"Opens", W(t.launch_target)});
    if (rule_match::has_rules(t.allowed) && t.strictness != Strictness::L1_Gentle) rows.push_back({L"Allowed apps", W(rule_match::rules_summary(t.allowed))});
    rows.push_back({L"Sound", W(std::string(timbre_label(t.pad.timbre)) + " pad" + (pad_tuned(t.pad) ? ", tuned" : ""))});

    constexpr float kKeyW = 94.0f, kStep = 21.0f; // from one value's baseline to the next one's capitals
    const std::wstring title = W(t.title);
    const float title_h = std::round(wrapped_cap_h(title, rr - l - 28.0f, fmt_wrap_h2_.Get()));
    std::vector<float> heights;
    float body_h = -kStep;
    for (const Row& row : rows) {
        heights.push_back(std::round(wrapped_cap_h(row.value, rr - l - kKeyW, fmt_wrap_body_.Get())) + (row.button ? kGapItem + kButtonH : 0.0f));
        body_h += heights.back() + kStep;
    }
    const bool can_start = !it.done && !active && it.o.day == today;
    const D2D1_RECT_F c = D2D1::RectF(r.left, r.top, r.right, r.top + kGapCard * 2.0f + title_h + kGapPart + body_h + kGapCard + kButtonH + (can_start ? kButtonH + kGapTight : 0.0f));
    if (!bare) draw_card(c);
    draw_wrapped_cap(title, l, c.top + kGapCard, rr - 28.0f, fmt_wrap_h2_.Get(), kTextPrimary);
    draw_remove(rr, c.top + kGapCard + kCap18 * 0.5f, "cal_d_x", [this]() { cal_clear_selection(); });

    float y = c.top + kGapCard + title_h + kGapPart;
    for (size_t i = 0; i < rows.size(); ++i) {
        draw_cap(rows[i].key, l, y + kCap14 - kCap12, l + kKeyW, fmt_fine_.Get(), kTextSecondary);
        draw_wrapped_cap(rows[i].value, l + kKeyW, y, rr, fmt_wrap_body_.Get(), kTextPrimary);
        if (rows[i].undo) {
            draw_undo(l + kKeyW + std::ceil(measure_text_w(rows[i].value, fmt_body_.Get())) + kGapItem + 14.0f, y + kCap14 * 0.5f, "cal_d_undone",
                      [this, t, o = it.o]() { mark_not_done(t, sched_.day_bucket(o.start_epoch_s)); });
        }
        if (rows[i].button) {
            const float by = y + heights[i] - kButtonH;
            draw_button(D2D1::RectF(l + kKeyW, by, l + kKeyW + button_w(rows[i].button), by + kButtonH), rows[i].button, "cal_d_rst", kBtn, [this, t, o = it.o]() {
                cal_set_exception(t, o, o.series_day, std::max(0, minute_of_day(t.start_time)), t.duration_minutes, L"");
                cal_reveal_min_ = std::max(0, minute_of_day(t.start_time));
            });
        }
        y += heights[i] + kStep;
    }

    // Equal buttons, two to a line
    const float half = std::floor((rr - l - kGapTight) * 0.5f);
    float by = c.bottom - kGapCard - kButtonH;
    draw_button(D2D1::RectF(l, by, l + half, by + kButtonH), L"Edit…", "cal_d_ed", kBtn, [this, t]() { open_edit_task(t); });
    const D2D1_RECT_F del = D2D1::RectF(rr - half, by, rr, by + kButtonH);
    draw_button(del, L"Delete", "cal_d_del", kBtnDeleteSoft, [this, del]() { cal_delete_selected(del); });
    if (can_start) {
        by -= kButtonH + kGapTight;
        draw_button(D2D1::RectF(l, by, l + half, by + kButtonH), L"Start", "cal_d_go", kBtnPrimary, [this, tid = t.id, target = t.launch_target]() { start_task_session(tid, false, target, /*show_today=*/true); });
        draw_button(D2D1::RectF(rr - half, by, rr, by + kButtonH), L"Start 5 min", "cal_d_five", kBtn, [this, tid = t.id]() { start_task_session(tid, true, "", /*show_today=*/true); });
    }
    return c.bottom;
}

// ----------------------------------------------------------------------------
// Popovers: quick add, "this day or all days", the mini month
// ----------------------------------------------------------------------------

void AppWindow::draw_cal_popovers(float w, float h) {
    const auto frame = [&](D2D1_RECT_F p, const char* eat_id) {
        fill_rrect(p, kCardRadius, kPopup);
        buttons_.push_back(HitButton{p, hash_cstr(eat_id), []() {}, true});
    };

    cal_qa_rect_ = D2D1::RectF(0, 0, 0, 0);
    if (cal_qa_.open) {
        const D2D1_RECT_F p = place_beside(cal_qa_.ghost, kQuickAddW, kPopPad * 6.0f + kButtonH * 4.0f + kCap13, w, h);
        cal_qa_rect_ = p;
        frame(p, "qa_eat");
        const float l = p.left + kPopPad, r = p.right - kPopPad;
        float y = p.top + kPopPad;
        draw_text_input(D2D1::RectF(l, y, r, y + kButtonH), TextFieldId::QuickTitle, in_quick_title_, L"Title");
        y += kButtonH + kPopPad;
        draw_text_input(D2D1::RectF(l, y, r, y + kButtonH), TextFieldId::QuickStep, in_quick_step_, L"First 5-minute step");
        y += kButtonH + kPopPad;
        draw_cap(W(date_word(cal_qa_.day, local_day_of(now_epoch())) + ", " + hhmm_of(cal_qa_.start) + " – " + hhmm_of(cal_qa_.end)), l, y, r, fmt_small_.Get(), kTextSecondary);
        y += kCap13 + kPopPad;
        draw_segmented(D2D1::RectF(l, y, r, y + kButtonH), {L"Work", L"Hobby", L"Fun"}, cal_qa_.bucket, "qa_b_", [this](int i) { cal_qa_.bucket = i; });
        y += kButtonH + kPopPad;
        const bool can_add = !text::trim_ascii(PlatformWin::to_utf8(in_quick_title_)).empty() && !first_step(PlatformWin::to_utf8(in_quick_step_)).empty();
        button_row(l, y, r, {}, {
            {L"Add Block", "qa_add", kBtnPrimary, [this]() { cal_quick_add_commit(); }, can_add},
            {L"More Options…", "qa_more", kBtn, [this]() {
                const CalQuickAdd q = cal_qa_;
                const std::wstring title = in_quick_title_, step = in_quick_step_;
                cal_close_popovers();
                open_new_block(q.day, q.start, q.end - q.start, q.bucket, title);
                load_steps(PlatformWin::to_utf8(step), {});
            }}});
    }

    cal_scope_rect_ = D2D1::RectF(0, 0, 0, 0);
    if (cal_scope_.open) {
        const float in = kScopeW - kPopPad * 2.0f;
        const float th = std::round(wrapped_cap_h(cal_scope_.title, in, fmt_wrap_h2_.Get())), qh = std::round(wrapped_cap_h(cal_scope_.question, in, fmt_wrap_body_.Get()));
        const D2D1_RECT_F p = place_beside(cal_scope_.place_at, kScopeW, kPopPad * 3.0f + th + 16.0f + qh + kButtonH, w, h);
        cal_scope_rect_ = p;
        frame(p, "sc_eat");
        const float l = p.left + kPopPad, r = p.right - kPopPad;
        draw_wrapped_cap(cal_scope_.title, l, p.top + kPopPad, r, fmt_wrap_h2_.Get(), kTextPrimary);
        draw_wrapped_cap(cal_scope_.question, l, p.top + kPopPad + th + 16.0f, r, fmt_wrap_body_.Get(), kTextPrimary);
        const bool del = cal_scope_.kind == CalScopeKind::Delete; // only the wider delete is red
        const auto choose = [this](std::function<void()> CalScope::* what) {
            return [this, what]() {
                const auto f = cal_scope_.*what;
                cal_close_popovers();
                if (f) f();
            };
        };
        button_row(l, p.bottom - kPopPad - kButtonH, r, {}, {
            {L"Only This Day", "sc_one", del ? kBtn : kBtnPrimary, choose(&CalScope::one)},
            {del ? L"Whole Block" : L"All Days", "sc_all", del ? kBtnDeleteSoft : kBtn, choose(&CalScope::all)},
            {L"Cancel", "sc_no", kBtn, [this]() { cal_close_popovers(); }}});
    }

    if (mm_.open && mm_.target == MiniMonthTarget::CalendarRange) draw_mini_month(w, h);
}

void AppWindow::draw_mini_month(float w, float h) {
    constexpr float kDayH = 26.0f, kCellH = 32.0f, kGap = 2.0f;
    constexpr float ph = kPopPad * 2.0f + kButtonH + 8.0f + kDayH + 6.0f * (kCellH + kGap) - kGap;
    const float x = std::floor(std::clamp(mm_.anchor.left, 8.0f, std::max(8.0f, w - kMiniMonthW - 8.0f)));
    float top = mm_.anchor.bottom + 6.0f;
    if (top + ph > h - 8.0f) top = std::max(8.0f, std::min(mm_.anchor.top - ph - 6.0f, h - ph - 8.0f));
    const D2D1_RECT_F p = D2D1::RectF(x, std::floor(top), x + kMiniMonthW, std::floor(top) + ph);
    mm_.rect = p;
    fill_rrect(p, kCardRadius, kPopup);
    buttons_.push_back(HitButton{p, hash_id("mm_eat", 6), []() {}, true});

    const float l = p.left + kPopPad, r = p.right - kPopPad, cw = (r - l) / 7.0f;
    float y = p.top + kPopPad;
    draw_button(D2D1::RectF(l, y, l + kButtonH, y + kButtonH), L"‹", "mm_prev", kBtnQuiet, [this]() { mm_.month_first = add_months(mm_.month_first, -1); });
    draw_button(D2D1::RectF(r - kButtonH, y, r, y + kButtonH), L"›", "mm_next", kBtnQuiet, [this]() { mm_.month_first = add_months(mm_.month_first, 1); });
    int my = 0, mmon = 0, md = 0;
    civil_from_days(mm_.month_first, my, mmon, md);
    draw_mid(W(std::string(month_name(mmon)) + " " + std::to_string(my)), l + kButtonH, y + kButtonH * 0.5f, r - kButtonH, fmt_h2_center_.Get(), kTextPrimary);
    y += kButtonH + 8.0f;
    for (int c = 0; c < 7; ++c) {
        const float cl = l + cw * static_cast<float>(c);
        draw_mid(kWdLabels[2][kWeekOrder[c]], cl, y + kDayH * 0.5f, cl + cw, fmt_small_mid_.Get(), kTextSecondary);
    }
    y += kDayH;
    const int64_t today = local_day_of(now_epoch()), start = monday_of(mm_.month_first);
    char id[24]{};
    for (int i = 0; i < 42; ++i) {
        const int64_t d = start + i;
        int yy = 0, mo = 0, dd = 0;
        civil_from_days(d, yy, mo, dd);
        const float cl = l + cw * static_cast<float>(i % 7), ct = y + (kCellH + kGap) * static_cast<float>(i / 7);
        const D2D1_RECT_F cell = D2D1::RectF(std::floor(cl + 1.0f), ct, std::floor(cl + cw - 1.0f), ct + kCellH);
        std::snprintf(id, sizeof(id), "mm_d%d", i);
        const uint64_t hk = hash_cstr(id);
        if (d == mm_.selected) fill_rrect(cell, kCtlRadius, kSegOn);
        else if (const float hv = hover_amount(hk); hv > 0.01f) fill_rrect(cell, kCtlRadius, rgba(255, 255, 255, 0.08f * hv));
        draw_mid(kDayNums[std::clamp(dd, 0, 31)], cell.left, ct + kCellH * 0.5f, cell.right, d == today || d == mm_.selected ? fmt_body_bold_mid_.Get() : fmt_body_mid_.Get(),
                 d == today ? kAccent : mo != mmon ? kTextMuted : kTextPrimary);
        buttons_.push_back(HitButton{cell, hk, [this, d]() { mini_month_pick(d); }, true});
    }
}

// ----------------------------------------------------------------------------
// Pointer and keys
// ----------------------------------------------------------------------------

float AppWindow::cal_minute_at(float y) const noexcept {
    return (y - cal_body_top_) / std::max(1.0f, cal_hour_h_) * 60.0f;
}

bool AppWindow::popovers_take_press(float x, float y) {
    if (mm_.open && !pt_in_rect(x, y, mm_.rect) && !pt_in_rect(x, y, mm_.anchor)) {
        mm_.open = false;
        request_redraw();
        // In a dialog the first press only closes the picker (it might land outside the dialog)
        if (modal_ != ModalKind::None) return true;
    }
    if (modal_ != ModalKind::None || page_ != NavPage::Schedule) return false;
    if (cal_scope_.open && !pt_in_rect(x, y, cal_scope_rect_)) {
        cal_close_popovers();
        return true;
    }
    if (cal_qa_.open && !pt_in_rect(x, y, cal_qa_rect_)) cal_close_popovers(); // a press on the grid starts over
    return false;
}

bool AppWindow::cal_mouse_down(float x, float y) {
    if (modal_ != ModalKind::None || page_ != NavPage::Schedule) return false;
    if ((cal_qa_.open && pt_in_rect(x, y, cal_qa_rect_)) || cal_scope_.open || (mm_.open && pt_in_rect(x, y, mm_.rect))) return false;

    if (cal_scroll_track_.right > cal_scroll_track_.left && cal_content_h_ > cal_viewport_h_ + 2.0f) {
        const D2D1_RECT_F hit{cal_scroll_track_.left - 4.0f, cal_scroll_track_.top, cal_scroll_track_.right + 3.0f, cal_scroll_track_.bottom};
        if (pt_in_rect(x, y, hit)) {
            const float track_h = std::max(1.0f, cal_scroll_track_.bottom - cal_scroll_track_.top);
            const float thumb_h = std::max(24.0f, track_h * (cal_viewport_h_ / cal_content_h_));
            const float ratio = cal_scroll_y_ / std::max(1.0f, cal_content_h_ - cal_viewport_h_);
            const float ty = cal_scroll_track_.top + ratio * (track_h - thumb_h);
            dragging_cal_scrollbar_ = true;
            scrollbar_drag_offset_ = (y >= ty && y <= ty + thumb_h) ? (y - ty) : (thumb_h * 0.5f);
            on_mouse_move(x, y);
            return true;
        }
    }
    if (cal_view_ == 2 || !pt_in_rect(x, y, cal_body_clip_)) return false;
    if (cal_panel_rect_.right > cal_panel_rect_.left && cal_panel_overlay_ && pt_in_rect(x, y, cal_panel_rect_)) return false;
    for (const auto& b : buttons_) {
        if (pt_in_rect(x, y, b.rect)) return false;
    }
    focused_field_ = TextFieldId::None;
    caret_to_end();

    const float m = cal_minute_at(y);
    for (auto it = cal_event_hits_.rbegin(); it != cal_event_hits_.rend(); ++it) {
        if (!pt_in_rect(x, y, it->rect)) continue;
        const CalItem& ci = cal_items_[static_cast<size_t>(it->day_idx)][static_cast<size_t>(it->item_idx)];
        cal_drag_ = CalDrag{};
        cal_drag_.mode = (y >= it->full.bottom - kResizeEdge) ? CalDragMode::Resize : CalDragMode::Move;
        cal_drag_.x0 = x;
        cal_drag_.y0 = y;
        cal_drag_.m0 = m;
        cal_drag_.day_idx = it->day_idx;
        cal_drag_.task_id = tasks_[ci.task].id;
        cal_drag_.o = ci.o;
        cal_drag_.new_start = ci.o.start_min;
        cal_drag_.new_dur = ci.o.duration_min;
        cal_drag_.new_day = ci.o.day;
        request_redraw();
        return true;
    }
    for (const auto& [r, di] : cal_col_hits_) {
        if (!pt_in_rect(x, y, r)) continue;
        cal_drag_ = CalDrag{};
        cal_drag_.mode = CalDragMode::Create;
        cal_drag_.x0 = x;
        cal_drag_.y0 = y;
        cal_drag_.m0 = m;
        cal_drag_.day_idx = di;
        request_redraw();
        return true;
    }
    return false;
}

void AppWindow::cal_mouse_drag(float x, float y) {
    CalDrag& d = cal_drag_;
    if (d.mode == CalDragMode::None || d.pending) return;
    const float m = cal_minute_at(y);
    if (d.mode == CalDragMode::Create) {
        if (!d.moved && std::abs(m - d.m0) < 6.0f) return;
        d.moved = true;
        d.new_start = std::clamp(static_cast<int>(std::floor(std::min(d.m0, m) / 15.0f)) * 15, 0, kMinutesPerDay - 15);
        d.new_end = std::clamp(std::max(static_cast<int>(std::ceil(std::max(d.m0, m) / 15.0f)) * 15, d.new_start + 15), 15, kMinutesPerDay);
        request_redraw();
        return;
    }
    if (!d.moved && std::hypot(x - d.x0, y - d.y0) < 4.0f) return;
    d.moved = true;
    const int s0 = d.o.start_min;
    const int dur = d.o.duration_min;
    if (d.mode == CalDragMode::Move) {
        d.new_start = std::clamp(snap_to(static_cast<float>(s0) + m - d.m0, 15), 0, kMinutesPerDay - std::min(dur, kMinutesPerDay));
        d.new_dur = dur;
        if (cal_n_ > 1) {
            for (const auto& [r, di] : cal_col_hits_) {
                if (x >= r.left && x < r.right) { d.new_day = cal_first_ + di; break; }
            }
        }
    } else {
        d.new_start = s0;
        d.new_dur = std::clamp(snap_to(static_cast<float>(dur) + m - d.m0, 5), 10, std::max(10, kMinutesPerDay - s0));
    }
    request_redraw();
}

void AppWindow::cal_mouse_up(float x, float y) {
    (void)x;
    (void)y;
    const CalDrag d = cal_drag_;
    if (d.mode == CalDragMode::None || d.pending) return;
    cal_drag_ = CalDrag{};
    const int64_t today = local_day_of(now_epoch());
    if (d.mode == CalDragMode::Create) {
        int s = d.new_start, e = d.new_end;
        if (!d.moved) {
            s = std::clamp(static_cast<int>(std::floor(d.m0 / 15.0f)) * 15, 0, kMinutesPerDay - 25);
            e = std::min(s + 25, kMinutesPerDay);
        }
        cal_clear_selection();
        cal_qa_ = CalQuickAdd{true, cal_first_ + d.day_idx, s, e, 0, {}};
        in_quick_title_.clear();
        in_quick_step_.clear();
        focused_field_ = TextFieldId::QuickTitle;
        caret_to_end();
        request_redraw();
        return;
    }
    const auto found = std::find_if(tasks_.begin(), tasks_.end(), [&](const TaskBlock& t) { return t.id == d.task_id; });
    if (found == tasks_.end()) return;
    const TaskBlock t = *found;
    const Occurrence o = d.o;
    if (!d.moved) {
        cal_select(t.id, o.series_day, o.day);
        return;
    }
    const std::string ok_day = short_date(o.series_day, today);
    const D2D1_RECT_F place_at = cal_scope_.place_at; // where the block was dropped, set while drawing it
    const bool repeating = task_is_repeating(t);

    if (d.mode == CalDragMode::Move) {
        const int ns = d.new_start;
        const int64_t nd = d.new_day;
        if (ns == o.start_min && nd == o.day) return;
        if (!repeating) {
            TaskBlock after = t;
            after.start_time = hhmm_of(ns);
            after.start_date = day_key(nd);
            after.scheduled_epoch_s = 0;
            after.end_time = SchedulerEngine::compute_end_hhmm(after.start_time, after.duration_minutes);
            if (nd != o.day || ns != o.start_min) after.completed = false;
            cal_select(t.id, nd, nd);
            cal_replace_task(t, after, W(t.title + " moved to " + short_date(nd, today) + ", " + hhmm_of(ns)));
            return;
        }
        auto one = [this, t, o, nd, ns, ok_day, today]() {
            cal_set_exception(t, o, nd, ns, o.duration_min,
                              W(t.title + " on " + ok_day + " moved to " + (nd == o.series_day ? "" : short_date(nd, today) + ", ") + hhmm_of(ns)));
        };
        if (o.moved || nd != o.day) { one(); return; } // another day, or a day already changed on its own
        cal_ask_scope(CalScopeKind::Move, t, o, place_at, one, [this, t, o, ns]() {
            TaskBlock after = t;
            after.start_time = hhmm_of(ns);
            after.end_time = SchedulerEngine::compute_end_hhmm(after.start_time, after.duration_minutes);
            cal_select(t.id, o.series_day, o.day);
            cal_replace_task(t, after, W(t.title + " now starts at " + hhmm_of(ns) + " on all days"));
        });
        cal_drag_ = d;
        cal_drag_.pending = true;
        return;
    }

    const int nn = d.new_dur;
    if (nn == o.duration_min) return;
    if (!repeating) {
        TaskBlock after = t;
        after.duration_minutes = nn;
        after.end_time = SchedulerEngine::compute_end_hhmm(after.start_time, nn);
        cal_select(t.id, o.series_day, o.day);
        cal_replace_task(t, after, W(t.title + " is now " + dur_text(nn)));
        return;
    }
    auto one = [this, t, o, nn, ok_day]() {
        cal_set_exception(t, o, o.day, o.start_min, nn, W(t.title + " on " + ok_day + " is now " + dur_text(nn)));
    };
    if (o.moved) { one(); return; }
    cal_ask_scope(CalScopeKind::Resize, t, o, place_at, one, [this, t, o, nn]() {
        TaskBlock after = t;
        after.duration_minutes = nn;
        after.end_time = SchedulerEngine::compute_end_hhmm(after.start_time, nn);
        cal_select(t.id, o.series_day, o.day);
        cal_replace_task(t, after, W(t.title + " is now " + dur_text(nn) + " on all days"));
    });
    cal_drag_ = d;
    cal_drag_.pending = true;
}

bool AppWindow::cal_wheel(int delta) {
    if (modal_ != ModalKind::None || page_ != NavPage::Schedule) return false;
    if (cal_panel_rect_.right > cal_panel_rect_.left && pt_in_rect(mouse_x_, mouse_y_, cal_panel_rect_)) {
        cal_panel_scroll_ = std::clamp(cal_panel_scroll_ - static_cast<float>(delta) * 0.45f, 0.0f,
                                       std::max(0.0f, cal_panel_content_h_ - cal_panel_view_h_));
        request_redraw();
        return true;
    }
    if (cal_view_ != 2) {
        cal_scroll_target_ = std::clamp(cal_scroll_target_ - static_cast<float>(delta) * 0.45f, 0.0f,
                                        std::max(0.0f, cal_content_h_ - cal_viewport_h_));
        animating_ = animations_enabled();
        request_redraw();
    }
    return true; // the Schedule page itself never scrolls
}

bool AppWindow::cal_key(WPARAM vk, bool ctrl, bool shift) {
    (void)shift;
    if (vk == VK_ESCAPE) {
        if (cal_drag_.mode != CalDragMode::None && !cal_drag_.pending) { cal_drag_ = CalDrag{}; request_redraw(); return true; }
        if (cal_scope_.open || cal_qa_.open || (mm_.open && mm_.target == MiniMonthTarget::CalendarRange)) { cal_close_popovers(); return true; }
        if (focused_field_ != TextFieldId::None) return false;
        if (cal_has_sel_ || cal_overview_open_) {
            cal_has_sel_ = false;
            cal_overview_open_ = false;
            request_redraw();
            return true;
        }
        return false;
    }
    if (focused_field_ == TextFieldId::QuickTitle || focused_field_ == TextFieldId::QuickStep) {
        if (vk == VK_RETURN) { cal_quick_add_commit(); return true; }
        return false;
    }
    if (focused_field_ != TextFieldId::None || ctrl) return false;
    if (cal_scope_.open) {
        if (vk == VK_RETURN) {
            const auto f = cal_scope_.one;
            cal_close_popovers();
            if (f) f();
            return true;
        }
        return false;
    }
    const float max_s = std::max(0.0f, cal_content_h_ - cal_viewport_h_);
    const auto scroll_to = [&](float v) {
        cal_scroll_target_ = std::clamp(v, 0.0f, max_s);
        animating_ = animations_enabled();
        request_redraw();
    };
    switch (vk) {
    case VK_LEFT:  cal_step(-1); return true;
    case VK_RIGHT: cal_step(1); return true;
    case 'T':      cal_go_today(); return true;
    case 'D':      cal_set_view(0); return true;
    case 'W':      cal_set_view(1); return true;
    case 'M':      cal_set_view(2); return true;
    case VK_DELETE: {
        if (!cal_has_sel_) return false;
        D2D1_RECT_F place_at = cal_panel_rect_;
        for (const auto& hit : cal_event_hits_) {
            const CalItem& it = cal_items_[static_cast<size_t>(hit.day_idx)][static_cast<size_t>(hit.item_idx)];
            if (tasks_[it.task].id == cal_sel_.task_id && it.o.series_day == cal_sel_.series_day) { place_at = hit.rect; break; }
        }
        cal_delete_selected(place_at);
        return true;
    }
    case VK_DOWN:  if (cal_view_ == 2) return false; scroll_to(cal_scroll_target_ + 48.0f); return true;
    case VK_UP:    if (cal_view_ == 2) return false; scroll_to(cal_scroll_target_ - 48.0f); return true;
    case VK_NEXT:  if (cal_view_ == 2) return false; scroll_to(cal_scroll_target_ + cal_viewport_h_ * 0.8f); return true;
    case VK_PRIOR: if (cal_view_ == 2) return false; scroll_to(cal_scroll_target_ - cal_viewport_h_ * 0.8f); return true;
    case VK_HOME:  if (cal_view_ == 2) return false; scroll_to(0.0f); return true;
    case VK_END:   if (cal_view_ == 2) return false; scroll_to(max_s); return true;
    default: break;
    }
    return false;
}

} // namespace lucent::win
