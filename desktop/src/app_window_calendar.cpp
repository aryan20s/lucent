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

constexpr float kHourColW    = 48.0f;
constexpr float kCalHeadH    = 42.0f;
constexpr float kPanelW      = 268.0f;
constexpr float kPanelPad    = 10.0f;  // the side panel's own padding when it floats over the calendar
constexpr float kDockMinW    = 880.0f; // content width that fits the calendar beside the side panel
constexpr float kQuickAddW   = 300.0f;
constexpr float kScopeW      = 336.0f;
constexpr float kMiniMonthW  = 256.0f;
constexpr float kResizeEdge  = 7.0f;
constexpr int kMinutesPerDay = 24 * 60;
constexpr D2D1_COLOR_F kGridLine  = rgba(186, 224, 255, 0.075f);
constexpr D2D1_COLOR_F kEventBase = rgba(14, 27, 48, 1.0f);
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

D2D1_COLOR_F with_alpha(D2D1_COLOR_F c, float a) noexcept { c.a = a; return c; }
D2D1_COLOR_F faded(D2D1_COLOR_F c, float f) noexcept { c.a *= f; return c; }

int snap_to(float v, int q) noexcept { return static_cast<int>(std::lround(v / static_cast<float>(q))) * q; }

int bucket_index(LifeBucket b) noexcept {
    return b == LifeBucket::Hobby ? 1 : (b == LifeBucket::Fun ? 2 : 0);
}

template <class Item>
int item_end(const Item& it) noexcept {
    return std::min(it.o.start_min + it.o.duration_min, kMinutesPerDay);
}

// Side-by-side lanes for overlapping blocks of one day. Overlapping starts 25 min or more apart
// cascade (the later one indented on top); closer starts split the column.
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
        bool cascade = true;
        for (size_t i = g0; i < g1 && cascade; ++i) {
            for (size_t j = i + 1; j < g1; ++j) {
                const Item& a = items[i];
                const Item& b = items[j];
                const bool overlap = b.o.start_min < item_end(a) && a.o.start_min < item_end(b);
                if (overlap && std::abs(a.o.start_min - b.o.start_min) < 25) { cascade = false; break; }
            }
        }
        for (size_t i = g0; i < g1; ++i) {
            items[i].lanes = std::max(1, static_cast<int>(lane_end.size()));
            items[i].cascade = cascade;
        }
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
    const float y = std::clamp(anchor.top, 40.0f, std::max(40.0f, h - ph - 8.0f));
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
                if (it.done) it.title_w += L" ✓";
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

    draw_text(L"Schedule", D2D1::RectF(view.left, y, view.right - 236.0f, y + kPageHeaderH), fmt_h1_.Get(), kTextPrimary);
    {
        const float top = y + (kPageHeaderH - kButtonH) * 0.5f;
        draw_button(D2D1::RectF(view.right - 220.0f - kMediumSpacing, top, view.right - 110.0f - kMediumSpacing, top + kButtonH),
                    L"New Habit…", "sc_nh", 0, [this]() { open_modal(ModalKind::NewHabit); });
        draw_button(D2D1::RectF(view.right - 110.0f, top, view.right, top + kButtonH), L"New Block…", "sc_nb", 1,
                    [this]() { open_modal(ModalKind::NewBlock); });
    }
    y += kPageHeaderH + kMediumSpacing;

    const bool docked = (view.right - view.left) >= kDockMinW;
    y = draw_cal_toolbar(view, y, docked) + kLargeSpacing;

    int64_t first = 0;
    int n = 0;
    cal_visible_range(first, n);
    cal_first_ = first;
    cal_n_ = n;
    cal_ensure_items(first, n, now_s);
    // A selection whose day is gone (deleted, moved away, another range) is dropped
    if (cal_has_sel_ && !cal_find_item(cal_sel_)) cal_has_sel_ = false;

    const float bottom = std::max(y + 160.0f, view.bottom);
    const D2D1_RECT_F card = D2D1::RectF(view.left, y, docked ? (view.right - kPanelW - kSectionSpacing) : view.right, bottom);
    cal_event_hits_.clear();
    cal_col_hits_.clear();
    if (cal_view_ == 2) {
        draw_cal_month(card, first, today, now_s);
    } else {
        draw_glass_card(card, 12.0f);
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
        draw_cal_panel(D2D1::RectF(card.right + kSectionSpacing, y, view.right, bottom), false, first, n, today);
    } else if (cal_overview_open_ || cal_has_sel_) {
        // Floats on the right, or on the left when the selected day sits under it
        const float pw = kPanelW + kPanelPad * 2.0f;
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
    return y0 + viewport_height_ - 16.0f;
}

float AppWindow::draw_cal_toolbar(D2D1_RECT_F view, float y, bool docked) {
    float x = view.left;
    draw_button(D2D1::RectF(x, y, x + kButtonH, y + kButtonH), L"‹", "cal_prev", 0, [this]() { cal_step(-1); });
    x += kButtonH + kMediumSpacing;
    draw_button(D2D1::RectF(x, y, x + 68.0f, y + kButtonH), L"Today", "cal_today", 0, [this]() { cal_go_today(); });
    x += 68.0f + kMediumSpacing;
    draw_button(D2D1::RectF(x, y, x + kButtonH, y + kButtonH), L"›", "cal_next", 0, [this]() { cal_step(1); });
    x += kButtonH + kMediumSpacing;

    const int64_t today = local_day_of(now_epoch());
    if (cal_range_view_ != cal_view_ || cal_range_anchor_ != cal_anchor_ || cal_range_today_ != today) {
        cal_range_view_ = cal_view_;
        cal_range_anchor_ = cal_anchor_;
        cal_range_today_ = today;
        cal_range_label_cache_ = cal_range_label();
        cal_range_label_w_ = measure_text_w(cal_range_label_cache_, fmt_h2_.Get());
    }
    const std::wstring& label = cal_range_label_cache_;
    const float right_w = 68.0f * 3.0f + 6.0f * 2.0f + (docked ? 0.0f : 8.0f + 88.0f);
    const float title_w = std::min(cal_range_label_w_ + 40.0f, view.right - x);
    const bool wrap = x + title_w + kSectionSpacing + right_w > view.right;

    // Range title: opens a mini month to jump to any day
    const D2D1_RECT_F tr = D2D1::RectF(x, y, x + title_w, y + kButtonH);
    draw_button(tr, L"", "cal_rng", 4, [this, tr]() {
        open_mini_month(MiniMonthTarget::CalendarRange, cal_anchor_ == kNoDay ? local_day_of(now_epoch()) : cal_anchor_, tr);
    });
    draw_text(label, D2D1::RectF(tr.left + 8.0f, tr.top, tr.right - 24.0f, tr.bottom), fmt_h2_.Get(), kTextPrimary);
    draw_text(L"▾", D2D1::RectF(tr.right - 22.0f, tr.top, tr.right - 6.0f, tr.bottom), fmt_small_.Get(), kTextMuted);
    if (mm_.open && mm_.target == MiniMonthTarget::CalendarRange) mm_.anchor = tr;

    const float ry = wrap ? (y + kButtonH + kMediumSpacing) : y;
    float rx = view.right - right_w;
    const wchar_t* names[3] = {L"Day", L"Week", L"Month"};
    const char* ids[3] = {"cal_v0", "cal_v1", "cal_v2"};
    for (int v = 0; v < 3; ++v) {
        draw_button(D2D1::RectF(rx, ry, rx + 68.0f, ry + kButtonH), names[v], ids[v], cal_view_ == v ? 5 : 0,
                    [this, v]() { cal_set_view(v); });
        rx += 68.0f + 6.0f;
    }
    if (!docked) {
        rx += 2.0f;
        const bool open = cal_overview_open_ || cal_has_sel_;
        draw_button(D2D1::RectF(rx, ry, rx + 88.0f, ry + kButtonH), L"Overview", "cal_ov", open ? 5 : 0, [this, open]() {
            cal_overview_open_ = !open;
            cal_has_sel_ = false;
            cal_panel_scroll_ = 0.0f;
            request_redraw();
        });
    }
    return ry + kButtonH;
}

// ----------------------------------------------------------------------------
// Day and Week: the time grid
// ----------------------------------------------------------------------------

void AppWindow::draw_cal_event(D2D1_RECT_F r, const CalItem& it, int64_t today, int64_t now_s, bool selected,
                               bool dragging, const std::wstring& drag_label) {
    const TaskBlock& t = tasks_[it.task];
    const D2D1_COLOR_F c = bucket_color(t.bucket);
    const auto& sess = sched_.session();
    const bool active = sess.active && sess.task_id == t.id && it.o.day == today;
    const bool past = !active && !dragging && (it.o.start_epoch_s + static_cast<int64_t>(it.o.duration_min) * 60) < now_s;
    const bool hover = !dragging && cal_drag_.mode == CalDragMode::None && pt_in_rect(mouse_x_, mouse_y_, r) &&
                       pt_in_rect(mouse_x_, mouse_y_, cal_body_clip_);
    float p = past ? 0.08f : 0.18f;
    if (active) p = 0.32f;
    else if (hover) p += 0.08f;
    constexpr float rad = 6.0f;

    if (dragging) {
        brush_->SetColor(rgba(0, 0, 0, 0.34f));
        dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + 2.0f, r.top + 6.0f, r.right + 2.0f, r.bottom + 8.0f), rad, rad), brush_.Get());
    }
    brush_->SetColor(mix_over_base(c, p));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get());
    brush_->SetColor(active ? kFocusRing : with_alpha(c, past ? 0.24f : 0.5f));
    dc_->DrawRoundedRectangle(inset_rrect(r, rad, 1.0f), brush_.Get(), 1.0f);
    if (selected || dragging) {
        brush_->SetColor(kFocusRing);
        dc_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left - 1.0f, r.top - 1.0f, r.right + 1.0f, r.bottom + 1.0f),
                                                    rad + 1.0f, rad + 1.0f), brush_.Get(), 2.0f);
    }

    const float h = r.bottom - r.top;
    const bool short_block = h < 33.0f;
    const float tx = r.left + 7.0f, txr = r.right - 5.0f;
    const float ty = r.top + (short_block ? 0.0f : 1.0f);
    draw_text(it.title_w, D2D1::RectF(tx, ty, txr, ty + std::min(16.0f, h)), fmt_mono_.Get(), past ? kTextMuted : kTextPrimary);
    if (short_block) return;

    float mx = tx;
    if (active && drag_label.empty()) {
        draw_text(L"Active", D2D1::RectF(mx, ty + 16.0f, txr, ty + 32.0f), fmt_mono_.Get(), kAccentCyan);
        mx += 44.0f;
    }
    const D2D1_COLOR_F meta_col = past ? kTextMuted : kTextSecondary;
    if (!drag_label.empty()) {
        draw_text(drag_label, D2D1::RectF(mx, ty + 16.0f, txr, ty + 32.0f), fmt_small_.Get(), meta_col);
    } else if (cal_view_ != 0) {
        draw_text(it.span_w, D2D1::RectF(mx, ty + 16.0f, txr, ty + 32.0f), fmt_small_.Get(), meta_col);
    } else {
        // Meta facts as columns with a fixed gap (day view has room for more than the time)
        std::vector<std::wstring> meta;
        meta.reserve(4);
        meta.push_back(it.span_w);
        meta.push_back(W(bucket_label(t.bucket)));
        meta.push_back(W(strictness_label(t.strictness)));
        if (task_is_repeating(t)) {
            if (!it.o.moved) meta.push_back(W(repeat_rule_label(t.repeat, task_first_day(t), today)));
            else if (it.o.series_day == it.o.day) meta.push_back(L"Changed on this day only");
            else meta.push_back(W("Moved from " + short_date(it.o.series_day, today)));
        }
        for (const auto& part : meta) {
            if (mx >= txr) break;
            const float pw = std::ceil(measure_text_w(part, fmt_small_.Get()));
            draw_text(part, D2D1::RectF(mx, ty + 16.0f, std::min(txr, mx + pw), ty + 32.0f), fmt_small_.Get(), meta_col);
            mx += pw + 18.0f;
        }
    }
    if (cal_view_ == 0 && !t.tiny_action.empty() && h >= 58.0f && drag_label.empty()) {
        draw_text(W("First step: " + t.tiny_action), D2D1::RectF(tx, ty + 32.0f, txr, ty + 48.0f), fmt_small_.Get(), kTextMuted);
    }
}

void AppWindow::draw_cal_grid(D2D1_RECT_F card, int64_t first, int n, int64_t today, int64_t now_s) {
    const float H = (cal_view_ == 0) ? 56.0f : 48.0f;
    cal_hour_h_ = H;
    const float hb = card.top + kCalHeadH;
    const float cols_l = card.left + kHourColW;
    const float cols_r = card.right - 1.0f;
    const float col_w = (cols_r - cols_l) / static_cast<float>(n);

    // Day header (stays put while the hours scroll)
    brush_->SetColor(rgba(18, 33, 58, 0.92f));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(card.left + 1.0f, card.top + 1.0f, card.right - 1.0f, hb), 11.0f, 11.0f), brush_.Get());
    dc_->FillRectangle(D2D1::RectF(card.left + 1.0f, card.top + 12.0f, card.right - 1.0f, hb), brush_.Get());
    brush_->SetColor(rgba(186, 224, 255, 0.12f));
    dc_->DrawLine(D2D1::Point2F(card.left + 1.0f, hb - 0.5f), D2D1::Point2F(card.right - 1.0f, hb - 0.5f), brush_.Get(), 1.0f);
    // "Mon 14" centred as a pair. Narrow columns all use two letters ("Mo 14"), then the date alone.
    if (cal_num_w_[0] <= 0.0f) {
        cal_num_w_[0] = measure_text_w(L"8", fmt_h2_.Get());
        cal_num_w_[1] = measure_text_w(L"28", fmt_h2_.Get());
    }
    const auto wd_label = [](int set, int wdi) -> std::wstring_view {
        return kWdLabels[set][wdi % 7];
    };
    const auto wd_width = [&](int set, int wdi) {
        float& w = cal_wd_w_[set][wdi];
        if (w <= 0.0f) w = measure_text_w(wd_label(set, wdi), fmt_small_.Get());
        return w;
    };
    const float widest_num = cal_num_w_[1] + 16.0f; // a two-digit date in today's pill
    int name_set = (cal_view_ == 0) ? 1 : 0;
    bool show_wd = true;
    if (cal_view_ != 0) {
        float widest = 0.0f;
        for (int w = 0; w < 7; ++w) widest = std::max(widest, wd_width(0, w));
        if (widest + 5.0f + widest_num > col_w - 6.0f) {
            name_set = 2;
            widest = 0.0f;
            for (int w = 0; w < 7; ++w) widest = std::max(widest, wd_width(2, w));
            show_wd = widest + 5.0f + widest_num <= col_w - 6.0f;
        }
    }
    for (int i = 0; i < n; ++i) {
        const int64_t d = first + i;
        const float cl = cols_l + col_w * static_cast<float>(i);
        const float cx = (cl + cl + col_w) * 0.5f;
        int yy = 0, mm = 0, dd = 0;
        civil_from_days(d, yy, mm, dd);
        const bool is_today = (d == today);
        const int wdi = weekday_of(d);
        const std::wstring_view wd = wd_label(name_set, wdi);
        const float wd_w = wd_width(name_set, wdi);
        const float num_w = cal_num_w_[dd >= 10 ? 1 : 0];
        const float num_box = is_today ? num_w + 16.0f : num_w;
        const float pair = wd_w + 5.0f + num_box;
        float x = std::floor(cx - (show_wd ? pair : num_box) * 0.5f);
        const float ty = card.top + 8.0f, tb = hb - 6.0f;
        if (show_wd) {
            draw_text(wd, D2D1::RectF(x, ty, x + wd_w + 2.0f, tb), fmt_small_.Get(), is_today ? kAccentCyan : kTextMuted);
            x += wd_w + 5.0f;
        }
        const std::wstring_view num = (dd >= 0 && dd <= 31) ? std::wstring_view(kDayNums[dd]) : std::wstring_view(L"1");
        if (is_today) {
            const float cy = std::floor((ty + tb) * 0.5f);
            const D2D1_RECT_F pr = D2D1::RectF(x, cy - 11.0f, x + num_box, cy + 11.0f);
            brush_->SetColor(rgba(92, 212, 255, 0.16f));
            dc_->FillRoundedRectangle(D2D1::RoundedRect(pr, 11.0f, 11.0f), brush_.Get());
            draw_text(num, pr, fmt_h2_center_.Get(), kAccentCyan);
        } else {
            draw_text(num, D2D1::RectF(x, ty, x + num_w + 4.0f, tb), fmt_h2_.Get(), kTextSecondary);
        }
    }

    cal_body_clip_ = D2D1::RectF(card.left + 1.0f, hb, card.right - 1.0f, card.bottom - 1.0f);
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
    if (any_today) {
        const float cl = cols_l + col_w * static_cast<float>(today - first);
        brush_->SetColor(rgba(92, 212, 255, 0.03f));
        dc_->FillRectangle(D2D1::RectF(cl, vis_top, cl + col_w, vis_bot), brush_.Get());
    }
    brush_->SetColor(kGridLine);
    for (int h = 1; h < 24; ++h) {
        const float ly = std::floor(top + static_cast<float>(h) * H) + 0.5f;
        if (ly < vis_top || ly > vis_bot) continue;
        dc_->DrawLine(D2D1::Point2F(cols_l, ly), D2D1::Point2F(cols_r, ly), brush_.Get(), 1.0f);
    }
    for (int i = 0; i < n; ++i) {
        const float lx = std::floor(cols_l + col_w * static_cast<float>(i)) + 0.5f;
        dc_->DrawLine(D2D1::Point2F(lx, vis_top), D2D1::Point2F(lx, vis_bot), brush_.Get(), 1.0f);
    }
    const int nm = local_minute_now(now_s);
    for (int h = 1; h < 24; ++h) {
        if (any_today && std::abs(h * 60 - nm) < 14) continue; // the clock label takes this place
        const float ly = top + static_cast<float>(h) * H;
        if (ly - 8.0f < vis_top || ly + 8.0f > vis_bot) continue; // only whole labels
        draw_text(kHourLabels[h], D2D1::RectF(card.left, ly - 8.0f, cols_l - 8.0f, ly + 8.0f), fmt_small_right_.Get(), kTextMuted);
    }

    const auto event_rect = [&](const CalItem& it, float cl, float cr) {
        const float s = static_cast<float>(it.o.start_min);
        const float e = static_cast<float>(item_end(it));
        const float t0 = top + s / 60.0f * H;
        const float hgt = std::max((e - s) / 60.0f * H - 2.0f, 18.0f);
        float l = 0.0f, r = 0.0f;
        if (it.cascade) {
            l = cl + 2.0f + 16.0f * static_cast<float>(it.lane);
            r = cr - 2.0f;
        } else {
            const float w = (cr - cl) / static_cast<float>(std::max(1, it.lanes));
            l = cl + w * static_cast<float>(it.lane) + 2.0f;
            r = l + w - 4.0f;
        }
        return D2D1::RectF(std::floor(l), std::floor(t0), std::floor(std::max(l + 10.0f, r)), std::floor(t0 + hgt));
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

    // Two-pass batching for lane-0 events (all fills/borders together, then all text together)
    // eliminates D2D geometry<->glyph shader switches while preserving exact Z-order for overlapping lanes!
    struct VisEvent {
        D2D1_RECT_F r{};
        int day_idx = 0;
        int item_idx = 0;
        bool active = false;
        bool past = false;
        bool hover = false;
    };
    std::vector<VisEvent> lane0;
    std::vector<VisEvent> upper;
    lane0.reserve(32);
    int sel_day = -1, sel_item = -1;
    D2D1_RECT_F sel_rect{};
    const auto& sess = sched_.session();
    const bool mouse_in_body = cal_drag_.mode == CalDragMode::None && pt_in_rect(mouse_x_, mouse_y_, cal_body_clip_);
    for (int i = 0; i < n; ++i) {
        const float cl = cols_l + col_w * static_cast<float>(i);
        const float cr = cl + col_w;
        cal_col_hits_.push_back({clipped(D2D1::RectF(cl, vis_top, cr, vis_bot)), i});
        const auto& items = cal_items_[static_cast<size_t>(i)];
        for (size_t k = 0; k < items.size(); ++k) {
            const CalItem& it = items[k];
            if (is_dragged(it)) continue;
            const D2D1_RECT_F r = event_rect(it, cl, cr);
            if (r.bottom < vis_top || r.top > vis_bot) continue;
            const bool selected = cal_has_sel_ && tasks_[it.task].id == cal_sel_.task_id && it.o.series_day == cal_sel_.series_day &&
                                  it.o.day == cal_sel_.day;
            if (selected) { sel_day = i; sel_item = static_cast<int>(k); sel_rect = r; continue; } // drawn last, on top
            const TaskBlock& t = tasks_[it.task];
            const bool active = sess.active && sess.task_id == t.id && it.o.day == today;
            const bool past = !active && (it.o.start_epoch_s + static_cast<int64_t>(it.o.duration_min) * 60) < now_s;
            const bool hover = mouse_in_body && pt_in_rect(mouse_x_, mouse_y_, r);
            VisEvent ve{r, i, static_cast<int>(k), active, past, hover};
            if (it.lane == 0) lane0.push_back(ve);
            else upper.push_back(ve);
            cal_event_hits_.push_back(CalEventHit{clipped(r), r, i, static_cast<int>(k)});
        }
    }
    // Pass 1a: all lane-0 event fills consecutively
    constexpr float kEvRad = 6.0f;
    for (const auto& ve : lane0) {
        const CalItem& it = cal_items_[static_cast<size_t>(ve.day_idx)][static_cast<size_t>(ve.item_idx)];
        const D2D1_COLOR_F c = bucket_color(tasks_[it.task].bucket);
        float p = ve.past ? 0.08f : 0.18f;
        if (ve.active) p = 0.32f;
        else if (ve.hover) p += 0.08f;
        brush_->SetColor(mix_over_base(c, p));
        dc_->FillRoundedRectangle(D2D1::RoundedRect(ve.r, kEvRad, kEvRad), brush_.Get());
    }
    // Pass 1b: all lane-0 event borders consecutively
    for (const auto& ve : lane0) {
        const CalItem& it = cal_items_[static_cast<size_t>(ve.day_idx)][static_cast<size_t>(ve.item_idx)];
        const D2D1_COLOR_F c = bucket_color(tasks_[it.task].bucket);
        brush_->SetColor(ve.active ? kFocusRing : with_alpha(c, ve.past ? 0.24f : 0.5f));
        dc_->DrawRoundedRectangle(inset_rrect(ve.r, kEvRad, 1.0f), brush_.Get(), 1.0f);
    }
    // Pass 2: all lane-0 event text consecutively
    for (const auto& ve : lane0) {
        const CalItem& it = cal_items_[static_cast<size_t>(ve.day_idx)][static_cast<size_t>(ve.item_idx)];
        const TaskBlock& t = tasks_[it.task];
        const float h = ve.r.bottom - ve.r.top;
        const bool short_block = h < 33.0f;
        const float tx = ve.r.left + 7.0f, txr = ve.r.right - 5.0f;
        const float ty = ve.r.top + (short_block ? 0.0f : 1.0f);
        draw_text(it.title_w, D2D1::RectF(tx, ty, txr, ty + std::min(16.0f, h)), fmt_mono_.Get(), ve.past ? kTextMuted : kTextPrimary);
        if (short_block) continue;
        float mx = tx;
        if (ve.active) {
            draw_text(L"Active", D2D1::RectF(mx, ty + 16.0f, txr, ty + 32.0f), fmt_mono_.Get(), kAccentCyan);
            mx += 44.0f;
        }
        const D2D1_COLOR_F meta_col = ve.past ? kTextMuted : kTextSecondary;
        if (cal_view_ != 0) {
            draw_text(it.span_w, D2D1::RectF(mx, ty + 16.0f, txr, ty + 32.0f), fmt_small_.Get(), meta_col);
        } else {
            std::vector<std::wstring> meta;
            meta.reserve(4);
            meta.push_back(it.span_w);
            meta.push_back(W(bucket_label(t.bucket)));
            meta.push_back(W(strictness_label(t.strictness)));
            if (task_is_repeating(t)) {
                if (!it.o.moved) meta.push_back(W(repeat_rule_label(t.repeat, task_first_day(t), today)));
                else if (it.o.series_day == it.o.day) meta.push_back(L"Changed on this day only");
                else meta.push_back(W("Moved from " + short_date(it.o.series_day, today)));
            }
            for (const auto& part : meta) {
                if (mx >= txr) break;
                const float pw = std::ceil(measure_text_w(part, fmt_small_.Get()));
                draw_text(part, D2D1::RectF(mx, ty + 16.0f, std::min(txr, mx + pw), ty + 32.0f), fmt_small_.Get(), meta_col);
                mx += pw + 18.0f;
            }
            if (!t.tiny_action.empty() && h >= 58.0f) {
                draw_text(W("First step: " + t.tiny_action), D2D1::RectF(tx, ty + 32.0f, txr, ty + 48.0f), fmt_small_.Get(), kTextMuted);
            }
        }
    }
    // Pass 3: overlapping upper-lane events (exact Z-order on top of lane 0)
    for (const auto& ve : upper) {
        draw_cal_event(ve.r, cal_items_[static_cast<size_t>(ve.day_idx)][static_cast<size_t>(ve.item_idx)], today, now_s, false, false, {});
    }
    if (sel_day >= 0) {
        draw_cal_event(sel_rect, cal_items_[static_cast<size_t>(sel_day)][static_cast<size_t>(sel_item)], today, now_s, true, false, {});
        cal_event_hits_.push_back(CalEventHit{clipped(sel_rect), sel_rect, sel_day, sel_item});
    }

    // The clock: a line across today's column, its time in the hour column
    if (any_today) {
        const float cl = cols_l + col_w * static_cast<float>(today - first);
        const float ly = std::floor(top + static_cast<float>(nm) / 60.0f * H);
        brush_->SetColor(kAccentCyan);
        dc_->FillRectangle(D2D1::RectF(cl, ly - 1.0f, cl + col_w, ly + 1.0f), brush_.Get());
        dc_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cl, ly), 5.0f, 5.0f), brush_.Get());
        brush_->SetColor(rgba(15, 28, 50, 1.0f));
        dc_->FillRectangle(D2D1::RectF(card.left + 4.0f, ly - 9.0f, cols_l - 4.0f, ly + 9.0f), brush_.Get());
        wchar_t nm_buf[8]{};
        std::swprintf(nm_buf, 8, L"%02d:%02d", nm / 60, nm % 60);
        draw_text(nm_buf, D2D1::RectF(card.left, ly - 9.0f, cols_l - 8.0f, ly + 9.0f), fmt_small_right_.Get(), kAccentCyan);
    }

    // A block being added: dashed, with its span
    const auto draw_ghost = [&](int day_idx, int s, int e) {
        if (day_idx < 0 || day_idx >= n) return;
        const float cl = cols_l + col_w * static_cast<float>(day_idx);
        const float t0 = std::floor(top + static_cast<float>(s) / 60.0f * H);
        const float hgt = std::max(static_cast<float>(e - s) / 60.0f * H - 2.0f, 18.0f);
        const D2D1_RECT_F g = D2D1::RectF(std::floor(cl + 2.0f), t0, std::floor(cl + col_w - 2.0f), std::floor(t0 + hgt));
        if (!dash_stroke_) {
            d2d_factory_->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT,
                                                                        D2D1_LINE_JOIN_ROUND, 10.0f, D2D1_DASH_STYLE_DASH),
                                            nullptr, 0, dash_stroke_.GetAddressOf());
        }
        brush_->SetColor(rgba(92, 212, 255, 0.12f));
        dc_->FillRoundedRectangle(D2D1::RoundedRect(g, 6.0f, 6.0f), brush_.Get());
        brush_->SetColor(kFocusRing);
        dc_->DrawRoundedRectangle(inset_rrect(g, 6.0f, 1.0f), brush_.Get(), 1.0f, dash_stroke_.Get());
        draw_text(W(hhmm_of(s) + " – " + hhmm_of(e)), D2D1::RectF(g.left + 7.0f, g.top + 1.0f, g.right - 5.0f, g.top + 17.0f),
                  fmt_mono_.Get(), kTextPrimary);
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
            shown.cascade = false;
            const int target = (cal_drag_.mode == CalDragMode::Move) ? static_cast<int>(cal_drag_.new_day - first) : di;
            const float cl = cols_l + col_w * static_cast<float>(std::clamp(target, 0, n - 1));
            const D2D1_RECT_F r = event_rect(shown, cl, cl + col_w);
            draw_cal_event(r, shown, today, now_s, false, true, W(span_text(cal_drag_.new_start, cal_drag_.new_dur)));
            cal_scope_.place_at = cal_scope_.open ? cal_scope_.place_at : r;
        }
    }
    dc_->PopAxisAlignedClip();

    if (cal_content_h_ > cal_viewport_h_ + 2.0f) {
        cal_scroll_track_ = D2D1::RectF(card.right - 7.0f, hb + 3.0f, card.right - 3.0f, card.bottom - 6.0f);
        draw_scroll_thumb(cal_scroll_track_, cal_scroll_y_, cal_content_h_, cal_viewport_h_, 24.0f, dragging_cal_scrollbar_);
    } else {
        cal_scroll_track_ = D2D1::RectF(0, 0, 0, 0);
    }
}

// ----------------------------------------------------------------------------
// Month
// ----------------------------------------------------------------------------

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

            constexpr float gap = 4.0f;
            const float gl = card.left + 8.0f, gr = card.right - 8.0f;
            const float cw = (gr - gl - gap * 6.0f) / 7.0f;
            const float gt = card.top + 34.0f, gb = card.bottom - 8.0f;
            const float ch = (gb - gt - gap * 5.0f) / 6.0f;
            char id[24]{};
            for (int i = 0; i < 42; ++i) {
                const int64_t d = first + i;
                const float x = gl + (cw + gap) * static_cast<float>(i % 7);
                const float y = gt + (ch + gap) * static_cast<float>(i / 7);
                const D2D1_RECT_F cell = D2D1::RectF(std::floor(x), std::floor(y), std::floor(x + cw), std::floor(y + ch));
                std::snprintf(id, sizeof(id), "mc_%d", i);
                const D2D1_RECT_F hit = clip_hit_rect(cell);
                if (hit.right > hit.left) {
                    buttons_.push_back(HitButton{hit, hash_cstr(id), [this, d]() { cal_anchor_ = d; cal_set_view(0); }, true});
                }
            }
            return;
        }
        cal_month_pending_bake_ = true;
        cal_month_pending_key_ = cur;
        cal_month_pending_card_ = card;
        cal_month_pending_now_s_ = now_s;
    }

    draw_glass_card(card, 12.0f);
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
    draw_glass_card(card, 12.0f);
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
    constexpr float gap = 4.0f;
    const float gl = card.left + 8.0f, gr = card.right - 8.0f;
    const float cw = (gr - gl - gap * 6.0f) / 7.0f;
    const float gt = card.top + 34.0f, gb = card.bottom - 8.0f;
    const float ch = (gb - gt - gap * 5.0f) / 6.0f;
    // Lines that fit under the day number. When a day has more, the last line says how many,
    // or, with room for one line only, "+N" ends it.
    constexpr float kLineH = 16.0f;
    const int max_items = std::max(1, static_cast<int>(std::floor((ch - 22.0f) / kLineH)));
    const bool show_time = cw >= 120.0f;

    struct MonthCellMeta {
        D2D1_RECT_F cell{};
        int dd = 1;
        bool is_today = false;
        float fa = 1.0f;
        float hv = 0.0f;
    };
    MonthCellMeta cells[42]{};
    char id[24]{};

    // Pass 1a: ALL 42 cell fills consecutively (single D2D FillRoundedRectangle batch)
    for (int i = 0; i < 42; ++i) {
        const int64_t d = first + i;
        const float x = gl + (cw + gap) * static_cast<float>(i % 7);
        const float y = gt + (ch + gap) * static_cast<float>(i / 7);
        const D2D1_RECT_F cell = D2D1::RectF(std::floor(x), std::floor(y), std::floor(x + cw), std::floor(y + ch));
        int yy = 0, mm = 0, dd = 0;
        civil_from_days(d, yy, mm, dd);
        const bool in_month = (mm == am && yy == ay);
        const bool is_today = (d == today);
        const float fa = in_month ? 1.0f : 0.42f;
        std::snprintf(id, sizeof(id), "mc_%d", i);
        const uint64_t hk = hash_cstr(id);
        const float hv = hover_amount(hk);
        cells[i] = MonthCellMeta{cell, dd, is_today, fa, hv};

        brush_->SetColor(faded(lerp_col(rgba(5, 12, 24, 0.34f), rgba(5, 12, 24, 0.50f), hv), fa));
        dc_->FillRoundedRectangle(D2D1::RoundedRect(cell, 8.0f, 8.0f), brush_.Get());

        if (register_hits) {
            const D2D1_RECT_F hit = clip_hit_rect(cell);
            if (hit.right > hit.left) {
                buttons_.push_back(HitButton{hit, hk, [this, d]() { cal_anchor_ = d; cal_set_view(0); }, true});
            }
        }
    }
    // Pass 1b: ALL 42 cell borders consecutively
    for (int i = 0; i < 42; ++i) {
        const auto& cm = cells[i];
        brush_->SetColor(cm.is_today ? rgba(92, 212, 255, 0.55f)
                                     : faded(lerp_col(rgba(138, 192, 246, 0.12f), rgba(138, 192, 246, 0.34f), cm.hv), cm.fa));
        dc_->DrawRoundedRectangle(inset_rrect(cm.cell, 8.0f, 1.0f), brush_.Get(), 1.0f);
    }
    // Pass 1c: ALL item dots consecutively
    for (int i = 0; i < 42; ++i) {
        const auto& cm = cells[i];
        const auto& items = cal_items_[static_cast<size_t>(i)];
        const int total = static_cast<int>(items.size());
        const bool one_line = (max_items == 1 && total > 1);
        const int shown = one_line ? 1 : ((total > max_items) ? max_items - 1 : total);
        float iy = cm.cell.top + 19.0f;
        for (int k = 0; k < shown; ++k) {
            const CalItem& it = items[static_cast<size_t>(k)];
            const TaskBlock& t = tasks_[it.task];
            const bool past = (it.o.start_epoch_s + static_cast<int64_t>(it.o.duration_min) * 60) < now_s;
            const float ia = cm.fa * (past ? 0.55f : 1.0f);
            brush_->SetColor(faded(bucket_color(t.bucket), ia));
            dc_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cm.cell.left + 9.5f, iy + 8.0f), 3.5f, 3.5f), brush_.Get());
            iy += kLineH;
        }
    }

    // Pass 2: ALL weekday headers, day numbers, and item text consecutively (single glyph shader pass!)
    for (int c = 0; c < 7; ++c) {
        const float x = gl + (cw + gap) * static_cast<float>(c);
        draw_text(kWdLabels[0][kWeekOrder[c]], D2D1::RectF(x, card.top + 8.0f, x + cw, card.top + 30.0f), fmt_small_mid_.Get(), kTextMuted);
    }
    for (int i = 0; i < 42; ++i) {
        const auto& cm = cells[i];
        const D2D1_RECT_F& cell = cm.cell;
        const std::wstring_view num = (cm.dd >= 0 && cm.dd <= 31) ? std::wstring_view(kDayNums[cm.dd]) : std::wstring_view(L"1");
        draw_text(num, D2D1::RectF(cell.left + 6.0f, cell.top + 2.0f, cell.right - 6.0f, cell.top + 19.0f),
                  fmt_mono_.Get(), cm.is_today ? kAccentCyan : faded(kTextSecondary, cm.fa));

        const auto& items = cal_items_[static_cast<size_t>(i)];
        const int total = static_cast<int>(items.size());
        const bool one_line = (max_items == 1 && total > 1);
        const int shown = one_line ? 1 : ((total > max_items) ? max_items - 1 : total);
        float iy = cell.top + 19.0f;
        for (int k = 0; k < shown; ++k) {
            const CalItem& it = items[static_cast<size_t>(k)];
            const bool past = (it.o.start_epoch_s + static_cast<int64_t>(it.o.duration_min) * 60) < now_s;
            const float ia = cm.fa * (past ? 0.55f : 1.0f);
            float tx = cell.left + 17.0f;
            if (show_time) {
                draw_text(it.start_w, D2D1::RectF(tx, iy, tx + 34.0f, iy + kLineH), fmt_small_.Get(), faded(kTextMuted, ia));
                tx += 35.0f;
            }
            const float tr = one_line ? cell.right - 30.0f : cell.right - 5.0f;
            draw_text(it.title_w, D2D1::RectF(tx, iy, tr, iy + kLineH), fmt_small_.Get(), faded(kTextSecondary, ia));
            if (one_line) {
                wchar_t pb[16]{};
                std::swprintf(pb, 16, L"+%d", total - 1);
                draw_text(pb, D2D1::RectF(tr, iy, cell.right - 5.0f, iy + kLineH),
                          fmt_small_right_.Get(), faded(kTextMuted, cm.fa));
            }
            iy += kLineH;
        }
        if (!one_line && total > shown) {
            wchar_t mb[24]{};
            std::swprintf(mb, 24, L"%d more", total - shown);
            draw_text(mb, D2D1::RectF(cell.left + 6.0f, iy, cell.right - 5.0f, iy + kLineH),
                      fmt_small_.Get(), faded(kTextMuted, cm.fa));
        }
    }
}

void AppWindow::draw_cal_empty(D2D1_RECT_F card) {
    const int64_t today = local_day_of(now_epoch());
    const int64_t a = (cal_anchor_ == kNoDay) ? today : cal_anchor_;
    const wchar_t* when = cal_view_ == 0 ? (a == today ? L"today" : L"on this day")
                        : (cal_view_ == 1 ? L"this week" : L"this month");
    const float pw = std::min(380.0f, card.right - card.left - 32.0f);
    constexpr float ph = 132.0f;
    const float cx = std::floor((card.left + card.right) * 0.5f);
    const float cy = std::floor((card.top + (cal_view_ == 2 ? 0.0f : kCalHeadH) + card.bottom) * 0.5f);
    const D2D1_RECT_F p = D2D1::RectF(cx - pw * 0.5f, cy - ph * 0.5f, cx + pw * 0.5f, cy + ph * 0.5f);
    fill_cached_grad_rrect(p, 12.0f, grad_modal_.Get());
    brush_->SetColor(kCardBorder);
    dc_->DrawRoundedRectangle(inset_rrect(p, 12.0f, 1.0f), brush_.Get(), 1.0f);
    const D2D1_RECT_F hit = clip_hit_rect(p);
    if (hit.right > hit.left) buttons_.push_back(HitButton{hit, hash_id("cal_empty_eat", 13), []() {}, true});
    draw_placeholder_message(p, std::wstring(L"No blocks ") + when, L"Create a time block to receive an on-time reminder.",
                             L"New Block…", "cal_empty_new", [this]() { open_modal(ModalKind::NewBlock); });
}

// ----------------------------------------------------------------------------
// Side panel
// ----------------------------------------------------------------------------

void AppWindow::draw_cal_panel(D2D1_RECT_F r, bool overlay, int64_t first, int n, int64_t today) {
    cal_panel_rect_ = r;
    D2D1_RECT_F inner = r;
    if (overlay) {
        brush_->SetColor(rgba(0, 0, 0, 0.30f));
        dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left - 10.0f, r.top + 4.0f, r.right, r.bottom + 6.0f), 16.0f, 16.0f), brush_.Get());
        brush_->SetColor(rgba(12, 24, 44, 0.97f));
        dc_->FillRoundedRectangle(D2D1::RoundedRect(r, 14.0f, 14.0f), brush_.Get());
        brush_->SetColor(rgba(164, 206, 255, 0.32f));
        dc_->DrawRoundedRectangle(inset_rrect(r, 14.0f, 1.0f), brush_.Get(), 1.0f);
        const D2D1_RECT_F hit = clip_hit_rect(r);
        if (hit.right > hit.left) buttons_.push_back(HitButton{hit, hash_id("cal_panel_eat", 13), []() {}, true});
        inner = D2D1::RectF(r.left + kPanelPad, r.top + kPanelPad, r.right - kPanelPad, r.bottom - kPanelPad);
    }
    cal_panel_view_h_ = std::max(1.0f, inner.bottom - inner.top);
    cal_panel_scroll_ = std::clamp(cal_panel_scroll_, 0.0f, std::max(0.0f, cal_panel_content_h_ - cal_panel_view_h_));

    // Cards scroll inside the panel; their hit areas are clipped to it like a dialog body
    const D2D1_RECT_F clip = D2D1::RectF(inner.left - 2.0f, inner.top - 1.0f, inner.right + 2.0f, inner.bottom + 1.0f);
    dc_->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_ALIASED);
    const D2D1_RECT_F saved_clip = modal_body_clip_;
    const bool saved_flag = modal_clipping_hits_;
    modal_body_clip_ = D2D1::RectF(std::max(inner.left, content_clip_.left), std::max(inner.top, content_clip_.top),
                                   std::min(inner.right, content_clip_.right), std::min(inner.bottom, content_clip_.bottom));
    modal_clipping_hits_ = true;

    const float start = inner.top - cal_panel_scroll_;
    float y = start;
    const CalItem* sel = cal_has_sel_ ? cal_find_item(cal_sel_) : nullptr;
    if (sel) {
        y = draw_cal_details_card(D2D1::RectF(inner.left, y, inner.right, y), *sel, today);
    } else {
        y = draw_cal_planned_card(D2D1::RectF(inner.left, y, inner.right, y), first, n) + kSectionSpacing;
        y = draw_cal_habits_card(D2D1::RectF(inner.left, y, inner.right, y));
    }
    cal_panel_content_h_ = y - start;

    modal_clipping_hits_ = saved_flag;
    modal_body_clip_ = saved_clip;
    dc_->PopAxisAlignedClip();
    if (cal_panel_content_h_ > cal_panel_view_h_ + 2.0f) {
        draw_scroll_thumb(D2D1::RectF(r.right - (overlay ? 5.0f : -5.0f) - 4.0f, inner.top, r.right - (overlay ? 5.0f : -5.0f), inner.bottom),
                          cal_panel_scroll_, cal_panel_content_h_, cal_panel_view_h_, 24.0f, false);
    }
}

float AppWindow::draw_cal_planned_card(D2D1_RECT_F r, int64_t first, int n) {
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
    const float h = sum > 0 ? (44.0f + 3.0f * 26.0f - 8.0f + 16.0f) : (44.0f + 18.0f + 16.0f);
    const D2D1_RECT_F c = D2D1::RectF(r.left, r.top, r.right, r.top + h);
    draw_glass_card(c, 12.0f);
    const float l = c.left + 16.0f, rr = c.right - 16.0f;
    draw_text(L"Planned", D2D1::RectF(l, c.top + 12.0f, rr - 90.0f, c.top + 36.0f), fmt_h2_.Get(), kTextSecondary);
    if (sum <= 0) {
        draw_text(L"Nothing planned in this range.", D2D1::RectF(l, c.top + 44.0f, rr, c.top + 62.0f), fmt_small_.Get(), kTextMuted);
        return c.bottom;
    }
    draw_text(cal_planned_sum_w_, D2D1::RectF(rr - 100.0f, c.top + 12.0f, rr, c.top + 36.0f), fmt_mono_right_.Get(), kTextPrimary);
    static constexpr const wchar_t* names[3] = {L"Work", L"Hobby", L"Fun"};
    static constexpr LifeBucket buckets[3] = {LifeBucket::Work, LifeBucket::Hobby, LifeBucket::Fun};
    float y = c.top + 44.0f;
    for (int b = 0; b < 3; ++b) {
        draw_text(names[b], D2D1::RectF(l, y, l + 50.0f, y + 18.0f), fmt_small_.Get(), kTextSecondary);
        const D2D1_RECT_F track = D2D1::RectF(l + 56.0f, y + 6.0f, rr - 76.0f, y + 12.0f);
        brush_->SetColor(rgba(255, 255, 255, 0.08f));
        dc_->FillRoundedRectangle(D2D1::RoundedRect(track, 3.0f, 3.0f), brush_.Get());
        if (totals[b] > 0) {
            const float fw = std::max(6.0f, (track.right - track.left) * static_cast<float>(totals[b]) / static_cast<float>(sum));
            brush_->SetColor(bucket_color(buckets[b]));
            dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(track.left, track.top, track.left + fw, track.bottom), 3.0f, 3.0f), brush_.Get());
        }
        draw_text(cal_planned_w_[b], D2D1::RectF(rr - 72.0f, y, rr, y + 18.0f), fmt_mono_right_.Get(), kTextPrimary);
        y += 26.0f;
    }
    return c.bottom;
}

float AppWindow::draw_cal_habits_card(D2D1_RECT_F r) {
    const float l = r.left + 16.0f, rr = r.right - 16.0f;
    if (habits_.empty()) {
        const std::wstring desc = L"Trigger brief reminders on system unlock, idle return, or after a focus block.";
        const float dh = measure_text_wrapped(desc, rr - l, fmt_wrap_small_.Get());
        const D2D1_RECT_F c = D2D1::RectF(r.left, r.top, r.right, r.top + 44.0f + 20.0f + 4.0f + dh + 12.0f + kRowButtonH + 16.0f);
        draw_glass_card(c, 12.0f);
        draw_text(L"Habits", D2D1::RectF(l, c.top + 12.0f, rr, c.top + 36.0f), fmt_h2_.Get(), kTextSecondary);
        float y = c.top + 44.0f;
        draw_text(L"No event-anchored habits", D2D1::RectF(l, y, rr, y + 20.0f), fmt_body_bold_.Get(), kTextPrimary);
        y += 24.0f;
        y += draw_text_wrapped(desc, l, y, rr - l, fmt_wrap_small_.Get(), kTextMuted) + 12.0f;
        draw_button(D2D1::RectF(l, y, l + 112.0f, y + kRowButtonH), L"New Habit…", "cal_hab_new", 0,
                    [this]() { open_modal(ModalKind::NewHabit); });
        return c.bottom;
    }
    const D2D1_RECT_F c = D2D1::RectF(r.left, r.top, r.right, r.top + list_card_height(habits_.size(), kRowTallH));
    draw_glass_card(c, 12.0f);
    draw_text(L"Habits", D2D1::RectF(l, c.top + 12.0f, rr, c.top + 36.0f), fmt_h2_.Get(), kTextSecondary);
    float y = c.top + kCardHeaderH;
    for (const auto& h : habits_) {
        const D2D1_RECT_F row = D2D1::RectF(c.left + 12.0f, y, c.right - 12.0f, y + kRowTallH);
        // The row opens the habit; its switch turns it on or off
        const std::string row_id = "cal_hab_" + h.id;
        const uint64_t hk = hash_id(row_id.c_str(), row_id.size());
        const D2D1_RECT_F hit = clip_hit_rect(row);
        if (hit.right > hit.left) buttons_.push_back(HitButton{hit, hk, [this, h]() { open_edit_habit(h); }, true});
        const std::string sw_id = "cal_hsw_" + h.id;
        draw_toggle_row(row, W(h.title), W(trigger_type_label(h.trigger_type)), h.enabled, sw_id.c_str(), [this, h]() {
            HabitTrigger copy = h;
            copy.enabled = !copy.enabled;
            db_.upsert_habit(copy);
            reload_cache();
        });
        const float hv = hover_amount(hk);
        if (hv > 0.01f) {
            brush_->SetColor(rgba(214, 238, 255, 0.05f * hv));
            dc_->FillRoundedRectangle(D2D1::RoundedRect(row, kCornerRadius, kCornerRadius), brush_.Get());
        }
        y += kRowTallH + kRowGap;
    }
    return c.bottom;
}

float AppWindow::draw_cal_details_card(D2D1_RECT_F r, const CalItem& it, int64_t today) {
    const TaskBlock& t = tasks_[it.task];
    const auto& sess = sched_.session();
    const bool active = sess.active && sess.task_id == t.id && it.o.day == today;
    const float l = r.left + 16.0f, rr = r.right - 16.0f;
    const float title_w = (rr - l) - kRowButtonH - 8.0f;
    const std::wstring title = W(t.title);
    const float title_h = std::max(kRowButtonH, measure_text_wrapped(title, title_w, fmt_wrap_h2_.Get()));

    enum class Extra { None, Restore, Sound };
    struct Row { const wchar_t* k; std::wstring v; Extra extra; float vh; };
    std::vector<Row> rows;
    rows.reserve(10);
    rows.push_back({L"When", W(date_word(it.o.day, today) + ", " + span_text(it.o.start_min, it.o.duration_min)), Extra::None, 0.0f});
    if (it.o.moved) {
        const int usual = std::max(0, minute_of_day(t.start_time));
        if (it.o.series_day == it.o.day) rows.push_back({L"Usually", W(span_text(usual, t.duration_minutes)), Extra::Restore, 0.0f});
        else rows.push_back({L"Moved from", W(short_date(it.o.series_day, today) + ", " + hhmm_of(usual)), Extra::Restore, 0.0f});
    }
    rows.push_back({L"Repeats", W(repeat_rule_label(t.repeat, task_first_day(t), today)), Extra::None, 0.0f});
    rows.push_back({L"Life bucket", W(bucket_label(t.bucket)), Extra::None, 0.0f});
    rows.push_back({L"Strictness", strict_word(t.strictness), Extra::None, 0.0f});
    if (!t.description.empty()) rows.push_back({L"Description", W(t.description), Extra::None, 0.0f});
    if (!t.tiny_action.empty()) rows.push_back({L"First step", W(t.tiny_action), Extra::None, 0.0f});
    if (!t.launch_target.empty()) rows.push_back({L"Opens", W(t.launch_target), Extra::None, 0.0f});
    if (rule_match::has_rules(t.allowed) && t.strictness != Strictness::L1_Gentle) rows.push_back({L"Allowed apps", W(rule_match::rules_summary(t.allowed)), Extra::None, 0.0f});
    rows.push_back({L"Sound", W(std::string(timbre_label(t.pad.timbre)) + " pad" + (pad_tuned(t.pad) ? ", tuned" : "")), Extra::Sound, 0.0f});

    constexpr float kKeyW = 84.0f;
    const float vx = l + kKeyW + 10.0f;
    const float vw = rr - vx;
    float kv_h = 0.0f;
    for (auto& row : rows) {
        row.vh = std::max(17.0f, measure_text_wrapped(row.v, vw - (row.extra == Extra::Sound ? kRowButtonH + 8.0f : 0.0f), fmt_wrap_small_.Get()));
        const float rh = row.extra == Extra::Restore ? row.vh + 6.0f + kRowButtonH
                       : (row.extra == Extra::Sound ? std::max(row.vh, kRowButtonH) : row.vh);
        kv_h += rh + 7.0f;
    }
    kv_h -= 7.0f;
    const bool done = it.done;
    const float pill_h = active ? 22.0f + 14.0f : 6.0f; // the Active badge, when running, is the only badge
    const float h = 14.0f + title_h + 8.0f + pill_h + kv_h + (done ? 10.0f + 18.0f : 0.0f) + 16.0f + kRowButtonH + 16.0f;
    const D2D1_RECT_F c = D2D1::RectF(r.left, r.top, r.right, r.top + h);
    draw_glass_card(c, 12.0f);

    float y = c.top + 14.0f;
    const float th = measure_text_wrapped(title, title_w, fmt_wrap_h2_.Get());
    draw_text_wrapped(title, l, y + std::max(0.0f, (kRowButtonH - th) * 0.5f), title_w, fmt_wrap_h2_.Get(), kTextPrimary);
    draw_button(D2D1::RectF(rr - kRowButtonH, y, rr, y + kRowButtonH), L"×", "cal_d_x", 0, [this]() { cal_clear_selection(); });
    y += title_h + 8.0f;

    if (active) draw_pill(D2D1::RectF(l, y, l + 64.0f, y + 22.0f), L"Active", rgba(84, 174, 255, 0.20f), kAccentCyan);
    y += pill_h;

    const Occurrence o = it.o;
    for (const auto& row : rows) {
        const float vy = (row.extra == Extra::Sound) ? y + std::max(0.0f, (kRowButtonH - row.vh) * 0.5f) : y;
        draw_text_wrapped(row.k, l, vy, kKeyW, fmt_wrap_small_.Get(), kTextMuted);
        draw_text_wrapped(row.v, vx, vy, vw - (row.extra == Extra::Sound ? kRowButtonH + 8.0f : 0.0f), fmt_wrap_small_.Get(), kTextPrimary);
        float rh = row.vh;
        if (row.extra == Extra::Restore) {
            const float by = y + row.vh + 6.0f;
            draw_button(D2D1::RectF(vx, by, vx + 80.0f, by + kRowButtonH), L"Restore", "cal_d_rst", 0, [this, t, o]() {
                cal_set_exception(t, o, o.series_day, std::max(0, minute_of_day(t.start_time)), t.duration_minutes, L"");
                cal_reveal_min_ = std::max(0, minute_of_day(t.start_time));
            });
            rh = row.vh + 6.0f + kRowButtonH;
        } else if (row.extra == Extra::Sound) {
            draw_button(D2D1::RectF(rr - kRowButtonH, y, rr, y + kRowButtonH), L"♪", "cal_d_pl", 0, [this, p = t.pad]() { play_pad_preview(p); });
            rh = std::max(row.vh, kRowButtonH);
        }
        y += rh + 7.0f;
    }
    y -= 7.0f;
    if (done) {
        y += 10.0f;
        draw_text(L"Completed ✓", D2D1::RectF(l, y, rr, y + 18.0f), fmt_mono_.Get(), kAccentMint);
        y += 18.0f;
    }
    y += 16.0f;

    float ax = l;
    if (!done && !active && o.day == today) {
        draw_button(D2D1::RectF(ax, y, ax + 60.0f, y + kRowButtonH), L"Start", "cal_d_go", 0,
                    [this, tid = t.id, target = t.launch_target]() {
            start_task_session(tid, false, target, /*show_today=*/true);
        });
        ax += 60.0f + kRowBtnGap;
        draw_button(D2D1::RectF(ax, y, ax + 60.0f, y + kRowButtonH), L"5 min", "cal_d_five", 0, [this, tid = t.id]() {
            start_task_session(tid, true, "", /*show_today=*/true);
        });
        ax += 60.0f + kRowBtnGap;
    }
    draw_button(D2D1::RectF(ax, y, ax + 64.0f, y + kRowButtonH), L"Edit…", "cal_d_ed", 0, [this, t]() { open_edit_task(t); });
    const D2D1_RECT_F del = D2D1::RectF(rr - kRowButtonH, y, rr, y + kRowButtonH);
    draw_button(del, L"×", "cal_d_del", 6, [this, del]() { cal_delete_selected(del); });
    return c.bottom;
}

// ----------------------------------------------------------------------------
// Popovers: quick add, "this day or all days", the mini month
// ----------------------------------------------------------------------------

void AppWindow::draw_cal_popovers(float w, float h) {
    const auto frame = [&](D2D1_RECT_F p, const char* eat_id) {
        brush_->SetColor(rgba(2, 6, 14, 0.50f));
        dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(p.left + 2.0f, p.top + 6.0f, p.right + 2.0f, p.bottom + 8.0f), 12.0f, 12.0f), brush_.Get());
        fill_cached_grad_rrect(p, 12.0f, grad_modal_.Get());
        brush_->SetColor(rgba(186, 224, 255, 0.34f));
        dc_->DrawRoundedRectangle(inset_rrect(p, 12.0f, 1.1f), brush_.Get(), 1.1f);
        buttons_.push_back(HitButton{p, hash_cstr(eat_id), []() {}, true});
    };

    if (cal_qa_.open) {
        constexpr float ph = 14.0f + 34.0f + 8.0f + 34.0f + 10.0f + 18.0f + 10.0f + 28.0f + 14.0f + kButtonH + 14.0f;
        const D2D1_RECT_F p = place_beside(cal_qa_.ghost, kQuickAddW, ph, w, h);
        cal_qa_rect_ = p;
        frame(p, "qa_eat");
        const float l = p.left + 14.0f, r = p.right - 14.0f;
        float y = p.top + 14.0f;
        draw_text_input(D2D1::RectF(l, y, r, y + 34.0f), TextFieldId::QuickTitle, in_quick_title_, L"Title");
        y += 34.0f + 8.0f;
        draw_text_input(D2D1::RectF(l, y, r, y + 34.0f), TextFieldId::QuickStep, in_quick_step_, L"First 5-minute step");
        y += 34.0f + 10.0f;
        const int64_t today = local_day_of(now_epoch());
        draw_text(W(date_word(cal_qa_.day, today) + ", " + hhmm_of(cal_qa_.start) + " – " + hhmm_of(cal_qa_.end)),
                  D2D1::RectF(l, y, r, y + 18.0f), fmt_small_.Get(), kTextSecondary);
        y += 18.0f + 10.0f;
        draw_segmented(D2D1::RectF(l, y, r, y + 28.0f), {L"Work", L"Hobby", L"Fun"}, cal_qa_.bucket, "qa_b_",
                       [this](int i) { cal_qa_.bucket = i; });
        y += 28.0f + 14.0f;
        const bool can_add = !text::trim_ascii(PlatformWin::to_utf8(in_quick_title_)).empty() && !first_step(PlatformWin::to_utf8(in_quick_step_)).empty();
        draw_button(D2D1::RectF(r - 96.0f, y, r, y + kButtonH), L"Add Block", "qa_add", 1, [this]() { cal_quick_add_commit(); }, can_add);
        draw_button(D2D1::RectF(r - 96.0f - 8.0f - 118.0f, y, r - 96.0f - 8.0f, y + kButtonH), L"More Options…", "qa_more", 0, [this]() {
            const CalQuickAdd q = cal_qa_;
            const std::wstring title = in_quick_title_;
            cal_close_popovers();
            const std::wstring step = in_quick_step_;
            open_new_block(q.day, q.start, q.end - q.start, q.bucket, title);
            load_steps(PlatformWin::to_utf8(step), {});
        });
    } else {
        cal_qa_rect_ = D2D1::RectF(0, 0, 0, 0);
    }

    if (cal_scope_.open) {
        const float qh = measure_text_wrapped(cal_scope_.question, kScopeW - 28.0f, fmt_wrap_small_.Get());
        const float ph = 14.0f + 20.0f + 6.0f + qh + 14.0f + kButtonH + 14.0f;
        const D2D1_RECT_F p = place_beside(cal_scope_.place_at, kScopeW, ph, w, h);
        cal_scope_rect_ = p;
        frame(p, "sc_eat");
        const float l = p.left + 14.0f, r = p.right - 14.0f;
        float y = p.top + 14.0f;
        draw_text(cal_scope_.title, D2D1::RectF(l, y, r, y + 20.0f), fmt_body_bold_.Get(), kTextPrimary);
        y += 20.0f + 6.0f;
        draw_text_wrapped(cal_scope_.question, l, y, r - l, fmt_wrap_small_.Get(), kTextSecondary);
        y += qh + 14.0f;
        const bool del = cal_scope_.kind == CalScopeKind::Delete;
        const float w_all = del ? 112.0f : 92.0f;
        float x = r - 80.0f;
        draw_button(D2D1::RectF(x, y, r, y + kButtonH), L"Cancel", "sc_no", 0, [this]() { cal_close_popovers(); });
        x -= 8.0f + w_all;
        draw_button(D2D1::RectF(x, y, x + w_all, y + kButtonH), del ? L"Whole Block" : L"All Days", "sc_all", del ? 6 : 0, [this]() {
            const auto f = cal_scope_.all;
            cal_close_popovers();
            if (f) f();
        });
        x -= 8.0f + 116.0f;
        draw_button(D2D1::RectF(x, y, x + 116.0f, y + kButtonH), L"Only This Day", "sc_one", del ? 0 : 1, [this]() { // only the wider delete is red
            const auto f = cal_scope_.one;
            cal_close_popovers();
            if (f) f();
        });
    } else {
        cal_scope_rect_ = D2D1::RectF(0, 0, 0, 0);
    }

    if (mm_.open && mm_.target == MiniMonthTarget::CalendarRange) draw_mini_month(w, h);
}

void AppWindow::draw_mini_month(float w, float h) {
    constexpr float pad = 10.0f, head = 30.0f, wd_h = 24.0f, cell_h = 32.0f, gap = 2.0f;
    constexpr float ph = pad + head + 6.0f + wd_h + 6.0f * (cell_h + gap) - gap + pad;
    float x = std::clamp(mm_.anchor.left, 8.0f, std::max(8.0f, w - kMiniMonthW - 8.0f));
    float y = mm_.anchor.bottom + 6.0f;
    if (y + ph > h - 8.0f) y = std::max(8.0f, mm_.anchor.top - ph - 6.0f);
    const D2D1_RECT_F p = D2D1::RectF(std::floor(x), std::floor(y), std::floor(x + kMiniMonthW), std::floor(y + ph));
    mm_.rect = p;
    brush_->SetColor(rgba(2, 6, 14, 0.50f));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(p.left + 2.0f, p.top + 6.0f, p.right + 2.0f, p.bottom + 8.0f), 12.0f, 12.0f), brush_.Get());
    fill_cached_grad_rrect(p, 12.0f, grad_modal_.Get());
    brush_->SetColor(rgba(186, 224, 255, 0.34f));
    dc_->DrawRoundedRectangle(inset_rrect(p, 12.0f, 1.1f), brush_.Get(), 1.1f);
    buttons_.push_back(HitButton{p, hash_id("mm_eat", 6), []() {}, true});

    const float l = p.left + pad, r = p.right - pad;
    float cy = p.top + pad;
    draw_button(D2D1::RectF(l, cy, l + head, cy + head), L"‹", "mm_prev", 0, [this]() { mm_.month_first = add_months(mm_.month_first, -1); });
    draw_button(D2D1::RectF(r - head, cy, r, cy + head), L"›", "mm_next", 0, [this]() { mm_.month_first = add_months(mm_.month_first, 1); });
    int my = 0, mmon = 0, md = 0;
    civil_from_days(mm_.month_first, my, mmon, md);
    draw_text(W(std::string(month_name(mmon)) + " " + std::to_string(my)), D2D1::RectF(l + head, cy, r - head, cy + head),
              fmt_small_center_.Get(), kTextPrimary);
    cy += head + 6.0f;
    const float cw = (r - l) / 7.0f;
    static constexpr const wchar_t* kLetters[7] = {L"Mo", L"Tu", L"We", L"Th", L"Fr", L"Sa", L"Su"};
    for (int c = 0; c < 7; ++c) {
        draw_text(kLetters[c], D2D1::RectF(l + cw * static_cast<float>(c), cy, l + cw * static_cast<float>(c + 1), cy + wd_h),
                  fmt_small_mid_.Get(), kTextMuted);
    }
    cy += wd_h;
    const int64_t today = local_day_of(now_epoch());
    const int64_t start = monday_of(mm_.month_first);
    char id[24]{};
    for (int i = 0; i < 42; ++i) {
        const int64_t d = start + i;
        int yy = 0, mo = 0, dd = 0;
        civil_from_days(d, yy, mo, dd);
        const float cx = l + cw * static_cast<float>(i % 7);
        const float ry = cy + (cell_h + gap) * static_cast<float>(i / 7);
        const D2D1_RECT_F cell = D2D1::RectF(std::floor(cx + 1.0f), ry, std::floor(cx + cw - 1.0f), ry + cell_h);
        std::snprintf(id, sizeof(id), "mm_d%d", i);
        const uint64_t hk = hash_cstr(id);
        const float hv = hover_amount(hk);
        if (d == mm_.selected) {
            brush_->SetColor(kSegActiveBg);
            dc_->FillRoundedRectangle(D2D1::RoundedRect(cell, 6.0f, 6.0f), brush_.Get());
            brush_->SetColor(kSegActiveRim);
            dc_->DrawRoundedRectangle(inset_rrect(cell, 6.0f, 1.0f), brush_.Get(), 1.0f);
        } else if (hv > 0.01f) {
            brush_->SetColor(rgba(214, 238, 255, 0.10f * hv));
            dc_->FillRoundedRectangle(D2D1::RoundedRect(cell, 6.0f, 6.0f), brush_.Get());
        }
        const bool out = (mo != mmon);
        draw_text(std::to_wstring(dd), cell, d == today ? fmt_small_center_.Get() : fmt_small_mid_.Get(),
                  d == today ? kAccentCyan : (out ? kTextMuted : kTextPrimary));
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
