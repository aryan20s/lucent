// Plan Today, the To Do list, and the prompts that come to the user: time up, pause over, break over,
// what is next, and time passing without a block.
#include "app_window_internal.hpp"
#include "lucent/text_util.hpp"

namespace lucent::win {

using namespace lucent::ui::theme;
using namespace lucent::win::detail;

namespace {

constexpr size_t kMaxPicks = 3;
constexpr int kPlanMinutes[4] = {15, 25, 45, 60};
constexpr int kLaterMinutes = 30;
constexpr int kMaxLater = 2;
constexpr uint32_t kPresentSec = 60;       // input this recent: somebody is there
constexpr int64_t kBreakLateSec = 30 * 60;   // a break over for longer was slept through
constexpr int64_t kAskNextSec = 10 * 60;     // after a restart, how long a finished block still asks what is next
constexpr size_t kTodoRows = 4;

bool blank(const std::wstring& s) { return text::trim_ascii(PlatformWin::to_utf8(s)).empty(); }
std::string typed(const std::wstring& s) { return text::trim_ascii(PlatformWin::to_utf8(s)); }

// The time, with its day when that is not today's date: "09:00", "Tue 09:00".
std::string slot_text(int64_t epoch_s, int64_t now_s) {
    const int64_t d = local_day_of(epoch_s);
    return (d == local_day_of(now_s) ? "" : std::string(weekday_short(weekday_of(d))) + " ") + clock_of(epoch_s);
}

// Why this is next, beside its name: "Missed at 14:00", "At 16:00", or why it waits.
std::string when_text(const NextUp& n) {
    if (n.start_epoch_s <= 0) return n.item.note;
    return (n.missed ? "Missed at " : "At ") + clock_of(n.start_epoch_s);
}

} // namespace

// ----------------------------------------------------------------------------
// Plan Today: over the whole screen when the day is first used, or in the window when asked for
// ----------------------------------------------------------------------------

int64_t AppWindow::logical_today(int64_t now_s) const {
    int64_t d = 0;
    return parse_day_key(sched_.day_bucket(now_s), d) ? d : local_day_of(now_s);
}

void AppWindow::open_plan(bool cover, const std::string& pick) {
    if (plan_open_) return;
    if (modal_ != ModalKind::None) close_modal();
    switch_page(NavPage::Today);
    ask_next_ = false;
    plan_open_ = true;
    plan_cover_ = cover;
    plan_picks_.clear();
    plan_msg_.clear();
    plan_step_id_.clear();
    in_plan_step_.clear();
    refresh_plan();
    scroll_y_ = scroll_target_ = 0.0f;
    focused_btn_hash_ = 0;
    focused_field_ = TextFieldId::Capture;
    caret_to_end();
    if (!pick.empty()) plan_toggle(pick);
    if (cover) {
        const RECT mon = PlatformWin::active_monitor_rect(/*work_area=*/false);
        if (PlatformWin::is_exclusive_fullscreen()) PlatformWin::breakthrough_exclusive_fullscreen(); // nothing shows over one
        plan_was_in_tray_ = in_tray_;
        if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
        plan_back_ = WINDOWPLACEMENT{};
        plan_back_.length = sizeof(plan_back_);
        GetWindowPlacement(hwnd_, &plan_back_);
        plan_style_ = GetWindowLongPtrW(hwnd_, GWL_STYLE) & ~static_cast<LONG_PTR>(WS_VISIBLE);
        in_tray_ = false;
        SetWindowLongPtrW(hwnd_, GWL_STYLE, WS_POPUP | (GetWindowLongPtrW(hwnd_, GWL_STYLE) & WS_VISIBLE));
        SetWindowPos(hwnd_, HWND_TOPMOST, mon.left, mon.top, mon.right - mon.left, mon.bottom - mon.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        PlatformWin::bring_forward(hwnd_);
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        audio_.play_async(settings_.default_pad);
        last_qpc_ = qpc_now();
    } else if (in_tray_ || GetForegroundWindow() != hwnd_) {
        restore_from_tray();
    }
    request_redraw();
}

void AppWindow::close_plan() {
    if (!plan_open_) return;
    plan_open_ = false;
    focused_field_ = TextFieldId::None;
    focused_btn_hash_ = 0;
    caret_to_end();
    if (std::exchange(plan_cover_, false)) {
        SetWindowLongPtrW(hwnd_, GWL_STYLE, plan_style_ | (GetWindowLongPtrW(hwnd_, GWL_STYLE) & WS_VISIBLE));
        SetWindowPos(hwnd_, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        SetWindowPlacement(hwnd_, &plan_back_);
        if (plan_was_in_tray_) hide_to_tray();
    }
    request_redraw();
}

// Keeps the plan over the whole screen when its resolution or scale changes, and drops one left from yesterday.
void AppWindow::check_plan_window() {
    if (!plan_open_) return;
    if (plan_cover_) {
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        RECT rc{};
        if (GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi) && GetWindowRect(hwnd_, &rc) && !EqualRect(&rc, &mi.rcMonitor)) {
            const RECT& m = mi.rcMonitor;
            SetWindowPos(hwnd_, HWND_TOPMOST, m.left, m.top, m.right - m.left, m.bottom - m.top, SWP_NOACTIVATE);
        }
    }
    if (const int64_t minute = now_epoch() / 60; minute != plan_minute_) {
        refresh_plan(); // the times move on with the clock
        request_redraw();
    }
}

void AppWindow::refresh_plan() {
    const int64_t now_s = now_epoch();
    plan_minute_ = now_s / 60;
    plan_gen_ = data_gen_;
    plan_items_ = planner_.waiting(now_s);
    plan_today_ = planner_.today(now_s);
    std::erase_if(plan_picks_, [&](const PlanPick& p) { return !plan_item(p.id); });
    if (!plan_step_id_.empty() && !plan_item(plan_step_id_)) plan_step_id_.clear();
    std::vector<SlotWish> wishes;
    for (auto& p : plan_picks_) {
        if (p.at > 0 && p.at < now_s) p.at = 0; // the time set for it has passed
        wishes.push_back({p.minutes, p.at});
    }
    plan_slots_ = planner_.plan_slots(wishes, now_s);
}

void AppWindow::scroll_into_view(float top, float bottom) {
    if (!reveal_focus_) return;
    reveal_focus_ = false;
    const float below = bottom - content_clip_.bottom, above = content_clip_.top - top;
    if (below <= 0.0f && above <= 0.0f) return;
    scroll_target_ = std::max(0.0f, scroll_y_ + (below > 0.0f ? below : -above));
    if (!animations_enabled()) scroll_y_ = scroll_target_;
    animating_ = animations_enabled();
    request_redraw();
}

const PlanItem* AppWindow::plan_item(const std::string& id) const {
    const auto it = std::find_if(plan_items_.begin(), plan_items_.end(), [&](const PlanItem& i) { return i.id == id; });
    return it == plan_items_.end() ? nullptr : &*it;
}

// The next picked thing without a first step gets the field for it.
void AppWindow::ask_plan_step() {
    plan_step_id_.clear();
    in_plan_step_.clear();
    for (const auto& p : plan_picks_) {
        const PlanItem* i = plan_item(p.id);
        if (!i || !i->step.empty()) continue;
        plan_step_id_ = p.id;
        focused_field_ = TextFieldId::PlanStep;
        focused_btn_hash_ = 0;
        reveal_focus_ = true;
        caret_to_end();
        return;
    }
    if (focused_field_ == TextFieldId::PlanStep) focused_field_ = TextFieldId::None;
}

void AppWindow::plan_toggle(const std::string& id) {
    plan_msg_.clear();
    const auto it = std::find_if(plan_picks_.begin(), plan_picks_.end(), [&](const PlanPick& p) { return p.id == id; });
    const PlanItem* item = plan_item(id);
    if (it != plan_picks_.end()) {
        plan_picks_.erase(it);
    } else if (!item) {
        return;
    } else if (plan_picks_.size() >= kMaxPicks) {
        plan_msg_ = L"Three is enough for one day. Unselect one first.";
    } else {
        plan_picks_.push_back({id, std::clamp(item->minutes, 5, 480), 0});
    }
    refresh_plan();
    ask_plan_step();
    request_redraw();
}

void AppWindow::plan_time_edited() {
    const std::string t = typed(in_plan_time_);
    const int minute = t.size() >= 4 ? minute_of_day(t) : -1;
    if (minute < 0) return; // still typing
    for (auto& p : plan_picks_) if (p.id == plan_time_id_) p.at = Planner::next_at(minute, now_epoch());
    refresh_plan();
}

void AppWindow::plan_minutes_edited() {
    const int m = std::atoi(typed(in_plan_minutes_).c_str());
    if (m < 5 || m > 480) return; // still typing; the last good length stays
    for (auto& p : plan_picks_) if (p.id == plan_minutes_id_) p.minutes = m;
    refresh_plan();
}

void AppWindow::load_task_hours() {
    in_hours_from_ = to_wide(hhmm_of(settings_.task_from_min));
    in_hours_to_ = to_wide(hhmm_of(settings_.task_to_min));
}

void AppWindow::task_hours_edited() {
    const std::string a = typed(in_hours_from_), b = typed(in_hours_to_);
    const int from = a.size() >= 4 ? minute_of_day(a) : -1, to = b.size() >= 4 ? minute_of_day(b) : -1;
    if (from < 0 || to < 0 || from == to) return; // said beside the fields; the last good hours stay
    settings_.task_from_min = from;
    settings_.task_to_min = to;
    planner_.set_hours({from, to});
    persist_settings();
}

bool AppWindow::save_plan_step() {
    const PlanItem* item = plan_item(plan_step_id_);
    if (!item || blank(in_plan_step_)) return false;
    planner_.set_step(*item, typed(in_plan_step_));
    reload_cache();
    refresh_plan();
    ask_plan_step();
    plan_msg_.clear();
    return true;
}

void AppWindow::plan_done() {
    const int64_t now_s = now_epoch();
    settings_.plan_day = sched_.day_bucket(now_s);
    persist_settings();
    // The plan showed these already: today's blocks, and unfinished ones of earlier days
    std::erase_if(missed_, [&](const ReminderEvent& e) {
        const auto t = e.is_habit ? std::nullopt : db_.get_task(e.source_id);
        return !e.is_habit && (!t || !task_is_repeating(*t) || sched_.day_bucket(e.fire_epoch_s) == settings_.plan_day);
    });
    planner_.mark_due(planner_.due_now(now_s), now_s);
    close_plan();
    show_next_queued_reminder();
}

void AppWindow::plan_commit(bool start) {
    if (!blank(in_plan_step_)) save_plan_step();
    ask_plan_step();
    if (const PlanItem* i = plan_item(plan_step_id_)) {
        plan_msg_ = L"Write the first 5-minute step of “" + to_wide(i->title) + L"”.";
        request_redraw();
        return;
    }
    const int64_t now_s = now_epoch();
    refresh_plan();
    if (plan_picks_.empty()) {
        const auto next = start && !plan_today_.empty() ? std::optional<NextUp>(plan_today_.front()) : std::nullopt;
        if (start && !next) return;
        plan_done();
        if (next) start_next(*next, false);
        return;
    }
    std::string first, launch;
    for (size_t i = 0; i < plan_picks_.size(); ++i) {
        const PlanItem* item = plan_item(plan_picks_[i].id);
        if (!item) continue;
        const std::string id = planner_.schedule(*item, start && i == 0 ? now_s : plan_slots_[i], plan_picks_[i].minutes, settings_.default_pad);
        if (first.empty()) { first = id; launch = item->launch_target; }
    }
    const size_t n = plan_picks_.size();
    const int64_t from = plan_slots_.empty() ? now_s : *std::min_element(plan_slots_.begin(), plan_slots_.end());
    plan_picks_.clear();
    reload_cache();
    plan_done();
    if (start && !first.empty()) start_task_session(first, false, launch);
    else show_toast(std::to_wstring(n) + (n == 1 ? L" block planned at " : L" blocks planned from ") + to_wide(slot_text(from, now_s)));
}

void AppWindow::take_day_off() {
    // What is scheduled still reminds. Work left over waits for the next plan as always.
    if (days_off_.left <= 0 && !days_off_.today) return;
    const int64_t now_s = now_epoch();
    if (!days_off_.today) settings_.day_off_at = now_s;
    after_this_.clear();
    sched_.stop_all(now_s, /*log_partial=*/true);
    db_.set_day_off(sched_.day_bucket(now_s), true);
    settings_.off_duty = true;
    settings_.off_duty_day = sched_.day_bucket(now_s);
    reload_cache();
    plan_done();
}

bool AppWindow::parking_costs_a_day() const noexcept {
    const ActiveSession& s = sched_.guarded(); // a habit never counts
    const int64_t running = s.active && s.bucket == LifeBucket::Work && s.source_kind != "habit" ? s.elapsed_seconds : 0;
    return days_off_.work_sec_today + running < kParkWorkSec && !days_off_.today && !settings_.off_duty;
}

int AppWindow::hour_quits_per_day() const {
    const std::string today = sched_.day_bucket(now_epoch());
    for (const CategoryRule& r : rules_in_force()) {
        const auto used = service_used_sec_.find(r.id);
        if (r.daily_limit_sec <= 0 || used == service_used_sec_.end()) continue; // always blocked is never "reached"
        if (used->second + guard_engine_.open_span_extra_seconds(r.id, today) >= r.daily_limit_sec) return kHourQuitsAtLimit;
    }
    return kHourQuitsPerDay;
}

// A day off goes back only shortly after it was taken: later it has been used.
void AppWindow::resume_focus() {
    const int64_t since = now_epoch() - settings_.day_off_at;
    const bool taken = on_day_off(), back = taken && since >= 0 && since <= kDayOffBackSec;
    if (back) db_.set_day_off(sched_.day_bucket(now_epoch()), false);
    settings_.off_duty = false;
    persist_settings();
    reload_cache();
    if (taken) show_toast(back ? L"The day off was given back" : L"Today still counts as a day off");
}

std::wstring AppWindow::next_day_off_text() const {
    return days_off_.work_days_to_next == 1 ? L"1 more working day earns one"
                                            : std::to_wstring(days_off_.work_days_to_next) + L" more working days earn one";
}

void AppWindow::draw_plan(float w, float h) {
    if (plan_gen_ != data_gen_) refresh_plan();
    const float col_w = std::min(w - 48.0f, 900.0f);
    const float l = std::floor((w - col_w) * 0.5f), r = l + col_w;
    const float y = h > 900.0f ? 56.0f : kPageTop;
    const int64_t today = logical_today(now_epoch());

    draw_cap(L"Plan Today", l, y + 6.0f, r, fmt_page_.Get(), kTextPrimary);
    const std::wstring date = to_wide(short_date(today, today));
    const float date_w = measure_text_w(date, fmt_small_.Get()), date_y = y + 6.0f + kCap28 - kCap13;
    clear_map(r - date_w, date_y + kCap13 * 0.5f, date_w);
    draw_cap(date, l, date_y, r, fmt_small_right_.Get(), kTextSecondary);
    const float sub = draw_cap(L"Choose up to three things. Each becomes a block with a time.", l, y + 6.0f + kCap28 + 18.0f, r, fmt_small_.Get(), kTextSecondary);

    // The lists scroll between the title and the buttons
    const float fy = h - (h > 900.0f ? 48.0f : kPageTop) - kButtonH;
    const float msg_h = plan_msg_.empty() ? 0.0f : message_h(plan_msg_, r - l) + kGapPart;
    content_clip_ = D2D1::RectF(l, sub + kGapCard, r, std::max(sub + kGapCard + 60.0f, fy - kGapPart - msg_h));
    viewport_height_ = content_clip_.bottom - content_clip_.top;
    dc_->PushAxisAlignedClip(D2D1::RectF(l - 4.0f, content_clip_.top, r + 4.0f, content_clip_.bottom), D2D1_ANTIALIAS_MODE_ALIASED);
    clipping_hits_ = true;
    const float top = content_clip_.top - scroll_y_;
    const float end = draw_plan_rows(l, top, r);
    clipping_hits_ = false;
    dc_->PopAxisAlignedClip();
    content_height_ = end - top;
    if (const float most = std::max(0.0f, content_height_ - viewport_height_); scroll_target_ > most) scroll_target_ = most;
    draw_scrollbar(content_clip_);
    if (!plan_msg_.empty()) draw_message(l, fy - msg_h, r, plan_msg_, 1);

    // What leaves the plan on the left, what completes it on the right
    const bool picked = !plan_picks_.empty();
    const bool ready = picked || !plan_today_.empty();
    std::vector<RowButton> left, right{{picked || !ready ? L"Start First Block" : L"Start Next Block", "pl_start", kBtnPrimary, [this]() { plan_commit(true); }, ready},
                                       {L"Save Plan", "pl_save", kBtn, [this]() { plan_commit(false); }, ready}};
    if (plan_cover_) {
        left.push_back({L"Day Off", "pl_off", kBtn, [this]() { take_day_off(); }, days_off_.today || days_off_.left > 0});
        if (plan_later_ < kMaxLater) {
            left.push_back({L"In 30 Minutes", "pl_later", kBtn, [this]() {
                ++plan_later_;
                plan_after_s_ = now_epoch() + kLaterMinutes * 60;
                close_plan();
                show_next_queued_reminder();
            }});
        }
        float x = l + 6.0f, rx = r;
        for (const auto& b : left) x += button_w(b.label) + kGapTight;
        for (const auto& b : right) rx -= button_w(b.label) + kGapTight;
        const std::wstring off = days_off_.left > 0 ? std::to_wstring(days_off_.left) + (days_off_.left == 1 ? L" day off left" : L" days off left") : next_day_off_text();
        clear_map(x, fy + kButtonH * 0.5f, std::min(rx - kGapItem - x, measure_text_w(off, fmt_small_.Get())));
        draw_mid(off, x, fy + kButtonH * 0.5f, rx - kGapItem, fmt_small_.Get(), kTextSecondary);
    } else {
        right.push_back({L"Cancel", "pl_cancel", kBtn, [this]() { close_plan(); }});
    }
    button_row(l, fy, r, std::move(left), std::move(right));
}

float AppWindow::draw_plan_rows(float left_edge, float y, float right_edge) {
    const float pad = card_pad(right_edge - left_edge), l = left_edge + pad, r = right_edge - pad;
    constexpr float kTrim = (kRowTwoH - kRowTwoBtnH) * 0.5f, kAskH = 54.0f;
    const bool none = plan_items_.empty();
    float body_h = none ? kEmptyTextH : static_cast<float>(plan_items_.size()) * kRowTwoH - kTrim * 2.0f;
    if (!plan_step_id_.empty()) body_h += plan_items_.back().id == plan_step_id_ ? kAskH - 6.0f : kAskH;
    const D2D1_RECT_F todo = D2D1::RectF(left_edge, y, right_edge, y + pad * 2.0f + kCap18 + kGapPart + body_h + kGapCard + capture_h());
    draw_card(todo);
    y = draw_cap(L"To Do", l, y + pad, r, fmt_h2_.Get(), kTextPrimary) + kGapPart;
    if (none) draw_empty(l, y, r, L"Nothing is waiting", L"Add one thing below to begin.");
    y -= kTrim;
    bool line = false;
    for (const PlanItem& it : plan_items_) {
        const auto pick = std::find_if(plan_picks_.begin(), plan_picks_.end(), [&](const PlanPick& p) { return p.id == it.id; });
        const bool on = pick != plan_picks_.end();
        const size_t nth = static_cast<size_t>(pick - plan_picks_.begin());
        const bool asks = plan_step_id_ == it.id;
        const float mid = y + kRowTwoH * 0.5f;
        const D2D1_RECT_F head = D2D1::RectF(l - kRowOverhang, y, r + kRowOverhang, y + kRowTwoH);
        const std::string rid = "pr_" + it.id;
        const uint64_t hk = hash_cstr(rid.c_str());
        if (line) draw_line(l, r, y);
        line = !asks;
        if (const float hv = hover_amount(hk); hv > 0.01f) fill_rrect(head, kCtlRadius, rgba(255, 255, 255, 0.05f * hv));
        if (focused_btn_hash_ == hk) {
            brush_->SetColor(kFocusRing);
            dc_->DrawRoundedRectangle(inset_rrect(head, kCtlRadius, 2.0f), brush_.Get(), 2.0f);
        }
        const D2D1_RECT_F hit = clip_hit_rect(head);
        if (hit.right > hit.left) buttons_.push_back(HitButton{hit, hk, [this, id = it.id]() { plan_toggle(id); }, true}); // its controls lie on top

        // The marker holds the order things were chosen in
        brush_->SetColor(on ? kAccent : kCheckOff);
        dc_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(l + 11.0f, mid), 11.0f, 11.0f), brush_.Get());
        if (on) draw_mid(std::to_wstring(nth + 1), l, mid, l + 22.0f, fmt_fine_bold_mid_.Get(), kOnPrimary);

        draw_remove(r, mid, "px_" + it.id, [this, it]() { drop_item(it); });
        float right = r - kGapCard;
        const auto box = [&](float x, float bw) { return D2D1::RectF(x, mid - kRowTwoBtnH * 0.5f, x + bw, mid + kRowTwoBtnH * 0.5f); };
        if (on) {
            constexpr float bw = 42.0f, cw = 72.0f, tw = 84.0f;
            float x = right - cw - bw * 4.0f;
            const float seg = x;
            fill_rrect(box(seg, right - seg), kCtlRadius, kSegTrack);
            const bool typing = plan_minutes_id_ == it.id && focused_field_ == TextFieldId::PlanMinutes;
            const bool usual = std::find(std::begin(kPlanMinutes), std::end(kPlanMinutes), pick->minutes) != std::end(kPlanMinutes);
            for (const int m : kPlanMinutes) {
                draw_button_dyn(box(x, bw), std::to_wstring(m), "pm_" + std::to_string(m) + it.id, pick->minutes == m && !typing ? kBtnOn : kBtnSeg, [this, id = it.id, m]() {
                    if (focused_field_ == TextFieldId::PlanMinutes) focused_field_ = TextFieldId::None;
                    for (auto& p : plan_picks_) if (p.id == id) p.minutes = m;
                    refresh_plan();
                });
                x += bw;
            }
            // Any other length, for today only: what is saved with the item stays
            if (typing) {
                draw_suffix_field(box(x, cw), TextFieldId::PlanMinutes, in_plan_minutes_, L"min");
            } else {
                draw_button_dyn(box(x, cw), usual ? std::wstring(L"Custom") : std::to_wstring(pick->minutes) + L" min", "pmc_" + it.id, usual ? kBtnSeg : kBtnOn,
                                [this, id = it.id, m = pick->minutes]() {
                    plan_minutes_id_ = id;
                    in_plan_minutes_ = std::to_wstring(m);
                    focused_field_ = TextFieldId::PlanMinutes;
                    focused_btn_hash_ = 0;
                    select_all_text();
                });
            }
            // The time is a button that turns into a field
            const std::string time = nth < plan_slots_.size() ? slot_text(plan_slots_[nth], now_epoch()) : std::string();
            const D2D1_RECT_F tr = box(seg - 6.0f - tw, tw);
            if (plan_time_id_ == it.id && focused_field_ == TextFieldId::PlanTime) {
                draw_text_input(tr, TextFieldId::PlanTime, in_plan_time_, L"09:00");
            } else {
                draw_button_dyn(tr, to_wide(time), "pt_" + it.id, kBtn, [this, id = it.id, at = nth < plan_slots_.size() ? plan_slots_[nth] : 0]() {
                    plan_time_id_ = id;
                    in_plan_time_ = to_wide(clock_of(at));
                    focused_field_ = TextFieldId::PlanTime;
                    focused_btn_hash_ = 0;
                    select_all_text();
                });
            }
            right = tr.left - kGapItem;
        }
        const float tx = l + 36.0f;
        draw_item_lines(tx, mid, right, it, asks ? L"Needs a first 5-minute step" : L"No first step yet");
        y += kRowTwoH;
        if (asks) {
            const float sy = y + 7.0f, bw = button_w(L"Set Step"), br = r - kGapCard;
            draw_text_input(D2D1::RectF(tx, sy, br - bw - kGapTight, sy + kButtonH), TextFieldId::PlanStep, in_plan_step_, L"First 5-minute step, like “Open the document”");
            draw_button(D2D1::RectF(br - bw, sy, br, sy + kButtonH), L"Set Step", "pl_step", kBtn, [this]() { save_plan_step(); }, !blank(in_plan_step_));
            scroll_into_view(head.top, sy + kButtonH + kGapItem);
            y += kAskH;
        }
    }
    if (focused_field_ == TextFieldId::Capture || focused_field_ == TextFieldId::CaptureStep) scroll_into_view(todo.bottom - pad - capture_h() - kGapItem, todo.bottom);
    draw_capture(l, todo.bottom - pad - capture_h(), r);
    y = todo.bottom;

    if (!plan_today_.empty()) {
        constexpr float kSpare = (kRowH - kCap14) * 0.5f;
        y += kGapCard;
        const D2D1_RECT_F c = D2D1::RectF(left_edge, y, right_edge, y + pad * 2.0f + kCap18 + kGapPart + static_cast<float>(plan_today_.size()) * kRowH - kSpare * 2.0f);
        draw_card(c);
        y = draw_cap(L"Already Planned", l, y + pad, r, fmt_h2_.Get(), kTextPrimary) + kGapPart - kSpare;
        for (size_t i = 0; i < plan_today_.size(); ++i) {
            const NextUp& b = plan_today_[i];
            const float mid = y + kRowH * 0.5f;
            if (i > 0) draw_line(l, r, y);
            draw_mid(to_wide(clock_of(b.start_epoch_s)), l, mid, l + 48.0f, fmt_body_.Get(), kTextSecondary);
            draw_mid(to_wide(b.item.title), l + 50.0f, mid, r - 90.0f, fmt_body_.Get(), kTextPrimary);
            draw_mid(b.missed ? std::wstring(L"Missed") : to_wide(dur_text(b.item.minutes)), r - 90.0f, mid, r, fmt_body_right_.Get(), b.missed ? kAccentAmber : kTextSecondary);
            y += kRowH;
        }
        y = c.bottom;
    }
    return y;
}

// Something to do: its name, then when it is due or why it waits, and its first step.
void AppWindow::draw_item_lines(float l, float mid, float r, const PlanItem& it, std::wstring_view no_step) {
    const std::wstring note = it.note == "To do" ? std::wstring() : to_wide(it.note), step = it.step.empty() ? std::wstring(no_step) : to_wide(it.step);
    if (!it.due_day.empty()) draw_two_lines(l, mid, r, to_wide(it.title), note, kDue, step);
    else draw_two_lines(l, mid, r, to_wide(it.title), {}, kDue, note.empty() ? step : note + L" · " + step);
}

// True when the plan used the key; letters go on to the focused field.
bool AppWindow::plan_key(WPARAM vk, bool shift) {
    const TextFieldId f = focused_field_;
    if (vk == VK_ESCAPE) {
        if (f != TextFieldId::None) focused_field_ = TextFieldId::None;
        else if (!plan_cover_) close_plan();
    } else if (vk == VK_TAB) {
        // One ring: the fields, then every button, top to bottom
        std::vector<uint64_t> stops;
        for (const auto& b : buttons_) if (b.enabled) stops.push_back(b.hash);
        const size_t nf = fields_.size(), n = nf + stops.size();
        if (n == 0) return true;
        size_t at = n;
        for (size_t i = 0; i < nf; ++i) if (f != TextFieldId::None && fields_[i].id == f) at = i;
        for (size_t i = 0; i < stops.size(); ++i) if (f == TextFieldId::None && focused_btn_hash_ != 0 && stops[i] == focused_btn_hash_) at = nf + i;
        const size_t to = at == n ? (shift ? n - 1 : 0) : (at + (shift ? n - 1 : 1)) % n;
        focused_btn_hash_ = to < nf ? 0 : stops[to - nf];
        focused_field_ = to < nf ? fields_[to].id : TextFieldId::None;
        caret_to_end();
    } else if (vk == VK_RETURN || (vk == VK_SPACE && f == TextFieldId::None)) {
        if (f == TextFieldId::PlanStep) save_plan_step();
        else if (f == TextFieldId::PlanTime || f == TextFieldId::PlanMinutes) focused_field_ = TextFieldId::None;
        else if (f == TextFieldId::Capture && blank(in_capture_)) { focused_field_ = TextFieldId::None; focused_btn_hash_ = hash_cstr("pl_start"); }
        else if (f != TextFieldId::None) capture_enter();
        else if (const auto b = std::find_if(buttons_.begin(), buttons_.end(), [&](const HitButton& x) { return x.enabled && x.hash == focused_btn_hash_; });
                 focused_btn_hash_ != 0 && b != buttons_.end()) {
            const auto click = b->on_click; // the click may rebuild buttons_
            click();
        }
    } else {
        const bool scrolls = vk == VK_NEXT || vk == VK_PRIOR || vk == VK_UP || vk == VK_DOWN || vk == VK_HOME || vk == VK_END;
        return f == TextFieldId::None && !scrolls;
    }
    request_redraw();
    return true;
}

// ----------------------------------------------------------------------------
// Adding something to do: a title, then its first 5-minute step
// ----------------------------------------------------------------------------

float AppWindow::capture_h() const {
    if (blank(in_capture_)) return kButtonH;
    const bool due = !parse_quick_entry(typed(in_capture_), logical_today(now_epoch())).due_day.empty();
    return kButtonH * 2.0f + kGapItem + (due ? kGapItem + kCap13 : 0.0f);
}

void AppWindow::draw_capture(float l, float y, float r) {
    constexpr float kAddW = 90.0f; // as wide as Start and × together
    const bool has_title = !blank(in_capture_);
    draw_text_input(D2D1::RectF(l, y, r - kAddW - kGapTight, y + kButtonH), TextFieldId::Capture, in_capture_, L"Add something, like “Finish lab report by Friday”");
    draw_button(D2D1::RectF(r - kAddW, y, r, y + kButtonH), L"Add", "cap_add", kBtn, [this]() { capture_enter(/*from_button=*/true); }, has_title);
    if (!has_title) return;
    y += kButtonH + kGapItem;
    draw_text_input(D2D1::RectF(l, y, r - kAddW - kGapTight, y + kButtonH), TextFieldId::CaptureStep, in_capture_step_, L"First 5-minute step, like “Open the document”");
    const int64_t today = logical_today(now_epoch());
    if (const QuickEntry e = parse_quick_entry(typed(in_capture_), today); !e.due_day.empty()) {
        draw_cap(to_wide(due_label(e.due_day, today)), l, y + kButtonH + kGapItem, r, fmt_small_.Get(), kDue);
    }
}

// Enter in the title goes on to the step; with both, it is added.
void AppWindow::capture_enter(bool from_button) {
    if (blank(in_capture_)) {
        focused_field_ = from_button ? TextFieldId::Capture : TextFieldId::None;
    } else if (blank(in_capture_step_)) {
        focused_field_ = TextFieldId::CaptureStep;
        focused_btn_hash_ = 0;
    } else {
        const QuickEntry e = parse_quick_entry(typed(in_capture_), logical_today(now_epoch()));
        const std::string id = planner_.add(e.title, typed(in_capture_step_), e.due_day);
        if (id.empty()) {
            show_toast(L"Could not save. Try again.");
            return;
        }
        in_capture_.clear();
        in_capture_step_.clear();
        focused_field_ = TextFieldId::Capture;
        reload_cache();
        if (plan_open_) {
            refresh_plan();
            if (plan_picks_.size() < kMaxPicks) plan_toggle(id);
            if (plan_step_id_.empty()) focused_field_ = TextFieldId::Capture;
        }
    }
    caret_to_end();
    request_redraw();
}

void AppWindow::drop_item(const PlanItem& item) {
    if (item.is_task) {
        const auto t = db_.get_task(item.id);
        if (!t) return;
        delete_with_undo(to_wide(item.title) + L" deleted",
            [this, id = item.id]() { db_.delete_task(id); reload_cache(); },
            [this, copy = *t]() { db_.upsert_task(copy); reload_cache(); });
        return;
    }
    const auto s = std::find_if(shelves_.begin(), shelves_.end(), [&](const ShelfItem& i) { return i.id == item.id; });
    if (s == shelves_.end()) return;
    const ShelfItem copy = *s;
    delete_with_undo(to_wide(item.title) + L" deleted",
        [this, id = copy.id]() { db_.delete_shelf_item(id); reload_cache(); },
        [this, copy]() { db_.upsert_shelf_item(copy); reload_cache(); });
}

// ----------------------------------------------------------------------------
// The To Do card on Today
// ----------------------------------------------------------------------------

void AppWindow::refresh_todo() {
    const int64_t now_s = now_epoch();
    if (todo_gen_ == data_gen_ && todo_min_ == now_s / 60 && todo_in_block_ == sched_.session().active) return;
    todo_gen_ = data_gen_;
    todo_min_ = now_s / 60;
    todo_in_block_ = sched_.session().active;
    todo_items_ = planner_.waiting(now_s);
    todo_next_ = planner_.next(now_s);
}

namespace {
constexpr float kTodoTrim = (kRowTwoH - kRowTwoBtnH) * 0.5f, kTodoEditW = 52.0f;
} // namespace

float AppWindow::todo_card_h(float w) {
    const float pad = card_pad(w), in = w - pad * 2.0f;
    const size_t shown = std::min(todo_items_.size(), kTodoRows);
    float body_h = shown > 0 ? static_cast<float>(shown) * kRowTwoH - kTodoTrim * 2.0f + kGapCard : 0.0f;
    for (size_t i = 0; i < shown; ++i) {
        const PlanItem& it = todo_items_[i];
        if (steps_open_ == it.id && !it.step.empty()) body_h += step_lines_height(checklist::steps_of(it.step, it.more), in - kTodoEditW - kGapTight) + kGapTight;
    }
    if (todo_items_.size() > shown) body_h += kGapPart + kCap13;
    return pad * 2.0f + kCap18 + kGapPart + body_h + capture_h();
}

void AppWindow::draw_todo_card(D2D1_RECT_F c) {
    const float pad = card_pad(c.right - c.left), l = c.left + pad, r = c.right - pad;
    constexpr float kTrim = kTodoTrim, kEditW = kTodoEditW;
    const size_t shown = std::min(todo_items_.size(), kTodoRows);
    const bool more = todo_items_.size() > shown, narrow = r - l < 480.0f;
    const float steps_r = r - kEditW - kGapTight;
    draw_card(c);
    float y = draw_cap(L"To Do", l, c.top + pad, r, fmt_h2_.Get(), kTextPrimary) + kGapPart - kTrim;
    const float field_y = list_end(c, todo_card_h(c.right - c.left)) - pad - capture_h();
    if (focused_field_ == TextFieldId::Capture || focused_field_ == TextFieldId::CaptureStep) scroll_into_view(field_y - kGapPart, field_y + capture_h() + pad + kGapItem);
    bool line = false;
    for (size_t i = 0; i < shown; ++i) {
        const PlanItem it = todo_items_[i];
        const auto steps = checklist::steps_of(it.step, it.more);
        const float mid = y + kRowTwoH * 0.5f;
        if (line) draw_line(l, r, y);
        line = true;
        draw_remove(r, mid, "tx_" + it.id, [this, it]() { drop_item(it); });
        float x = r - 26.0f; // controls, right to left
        const auto place = [&](float w) {
            const D2D1_RECT_F b = D2D1::RectF(x - w, mid - kRowTwoBtnH * 0.5f, x, mid + kRowTwoBtnH * 0.5f);
            x -= w + 4.0f;
            return b;
        };
        draw_button_dyn(place(64.0f), L"Start", "tw_" + it.id, kBtn, [this, it]() { start_item(it, false); });
        draw_button_dyn(place(52.0f), L"5 min", "tv_" + it.id, kBtnQuiet, [this, it]() { start_item(it, true); });
        const D2D1_RECT_F stp = place(steps_button_w(narrow));
        if (steps.empty()) draw_button_dyn(stp, narrow ? L"+" : L"Steps…", "stp_" + it.id, kBtnQuiet, [this, it]() { edit_plan_item(it); });
        else draw_steps_button(stp, it.id, steps.size(), narrow);
        draw_item_lines(l, mid, x - kGapTight, it, L"No first step yet");
        y += kRowTwoH;
        if (steps_open_ == it.id && !steps.empty()) {
            draw_step_lines(l, y, steps_r, steps);
            draw_button_dyn(D2D1::RectF(r - kEditW, y - 2.0f, r, y - 2.0f + kRowTwoBtnH), L"Edit…", "ty_" + it.id, kBtnQuiet, [this, it]() { edit_plan_item(it); });
            y += step_lines_height(steps, steps_r - l) + kGapTight;
            line = false;
        }
    }
    if (more) draw_cap(std::to_wstring(todo_items_.size() - shown) + L" more in Plan Today", l, y - kTrim + kGapPart, r, fmt_small_.Get(), kTextSecondary);
    draw_capture(l, field_y, r);
}

void AppWindow::start_item(const PlanItem& item, bool tiny) {
    if (item.step.empty()) { // it gets its first step in the plan
        open_plan(false, item.id);
        return;
    }
    start_session([this, item, tiny]() {
        const int64_t now_s = now_epoch();
        const std::string id = planner_.schedule(item, now_s, item.minutes, settings_.default_pad);
        return !id.empty() && sched_.start_task(id, tiny, now_s);
    }, item.launch_target);
}

void AppWindow::start_next(const NextUp& n, bool tiny) {
    if (n.start_epoch_s > 0) start_task_session(n.item.id, tiny, n.item.launch_target);
    else start_item(n.item, tiny);
}

// ----------------------------------------------------------------------------
// Ending and pausing a block
// ----------------------------------------------------------------------------

void AppWindow::finish_block(bool done) {
    const int64_t now_s = now_epoch();
    if (!sched_.session().active) return;
    if (sched_.session().source_kind != "habit") {
        ask_next_ = true;
        ask_next_at_ = now_s;
    }
    std::vector<ReminderEvent> after;
    const std::wstring title = to_wide(sched_.session().title);
    if (done) {
        after = sched_.complete_block(now_s);
        count_shipped(1);
    } else {
        sched_.stop_active(now_s, /*log_partial=*/true);
    }
    reload_cache();
    dispatch_reminders(after);
    if (!done || !sched_.can_undo_complete()) return;
    after_finish_.clear();
    for (const auto& r : after) after_finish_.push_back(r.source_id);
    undo_restore_ = [this]() { undo_finish(); };
    show_toast(title + L" completed", /*with_undo=*/true);
    toast_finish_ = true;
}

void AppWindow::count_shipped(int by) {
    telemetry_.shipped_blocks_total = std::max(0, telemetry_.shipped_blocks_total + by);
    telemetry_dirty_ = true;
    persist_telemetry();
}

void AppWindow::undo_finish() {
    if (toast_finish_) { // undone on the card: the toast has nothing left to offer
        toast_until_ms_ = 0; toast_msg_.clear(); toast_has_undo_ = toast_finish_ = false;
        undo_restore_ = nullptr;
    }
    if (!sched_.undo_complete(now_epoch())) return;
    count_shipped(-1);
    ask_next_ = false;
    // What its end brought up goes too
    const auto followed = [this](const ReminderEvent& r) {
        return r.is_habit && std::find(after_finish_.begin(), after_finish_.end(), r.source_id) != after_finish_.end();
    };
    std::erase_if(pending_reminders_, followed);
    if (reminder_win_.is_visible() && (reminder_win_.card().kind == "next" || (reminder_win_.card().kind.empty() && followed(reminder_win_.current())))) {
        reminder_win_.hide_reminder();
        show_next_queued_reminder();
    }
    reload_cache();
    refresh_sightline();
    request_redraw();
}

void AppWindow::mark_not_done(const TaskBlock& t, const std::string& day) {
    const auto mark = sched_.mark_not_done(t.id, day, now_epoch());
    if (!mark) return;
    count_shipped(-1);
    reload_cache();
    undo_restore_ = [this, m = *mark]() {
        if (sched_.mark_done_again(m, now_epoch())) count_shipped(1);
        reload_cache();
    };
    show_toast(to_wide(t.title) + L" marked as not done", /*with_undo=*/true);
}

void AppWindow::cancel_block() {
    const int minutes = sched_.session().elapsed_seconds >= 180 ? sched_.session().elapsed_seconds / 60 : 0; // logged from 3 min on
    if (!sched_.cancel_active(now_epoch())) return;
    reload_cache();
    show_toast(minutes > 0 ? L"Block cancelled. Its " + std::to_wstring(minutes) + L" min still count." : std::wstring(L"Block cancelled"));
}

void AppWindow::pause_for(int minutes) {
    if (!sched_.pause_for(minutes)) {
        if (const std::string why = pause_problem(sched_.session()); !why.empty()) show_toast(to_wide(why));
        return;
    }
    refresh_sightline();
    request_redraw();
}

void AppWindow::open_pause() {
    if (const std::string why = pause_problem(sched_.session()); !why.empty()) {
        show_toast(to_wide(why));
        return;
    }
    if (in_tray_) restore_from_tray();
    open_modal(ModalKind::PauseBlock);
    pause_minutes_ = session_is_gentle(sched_.session()) ? 0 : 10;
    in_pause_note_ = to_wide(first_step(sched_.session().tiny_action));
    focused_field_ = TextFieldId::PauseNote;
    select_all_text();
}

// ----------------------------------------------------------------------------
// Prompts
// ----------------------------------------------------------------------------

void AppWindow::show_prompt(PromptCard card, std::vector<std::pair<std::wstring, std::function<void()>>> buttons) {
    prompt_actions_.clear();
    for (auto& [label, fn] : buttons) {
        card.buttons.push_back(std::move(label));
        prompt_actions_.push_back(std::move(fn));
    }
    card.pad = settings_.default_pad;
    reminder_win_.show_prompt(std::move(card), settings_.fullscreen_breakthrough, qa_mode_);
}

void AppWindow::on_prompt(int button) {
    if (button < 0 || button >= static_cast<int>(prompt_actions_.size())) return;
    const auto fn = prompt_actions_[static_cast<size_t>(button)]; // it may show another prompt
    fn();
    refresh_sightline();
    show_next_queued_reminder();
}

void AppWindow::free_time() {
    time_check_.wait_until(now_epoch() + TimeCheck::kFreeSec);
}

void AppWindow::prompt_block_end() {
    const ActiveSession& s = sched_.session();
    PromptCard c{};
    c.kind = "end";
    c.badge = L"Time’s Up";
    c.meta = to_wide(dur_text(std::max(1, s.total_seconds / 60)));
    if (const int64_t now_s = now_epoch(); s.ended_epoch_s > 0 && now_s - s.ended_epoch_s >= 120) { // it waited for an answer, or the computer slept
        c.meta += L" · ended " + to_wide(local_day_of(s.ended_epoch_s) == local_day_of(now_s) ? "at " + clock_of(s.ended_epoch_s) : missed_when(s.ended_epoch_s, now_s, /*inside=*/true));
    }
    c.title = to_wide(s.title);
    if (const ActiveSession* held = sched_.held()) c.line = L"“" + to_wide(held->title) + L"” goes on after this.";
    c.repeat_sec = 30;
    const auto extend = [this]() { sched_.extend_minutes(15); };
    const auto done = [this]() { finish_block(true); };
    const auto stop = [this]() { finish_block(false); };
    if (s.task_id.empty()) show_prompt(std::move(c), {{L"Done", done}, {L"Extend 15 min", extend}});
    else if (s.tiny_mode) show_prompt(std::move(c), {{L"Keep Going 15 min", extend}, {L"Enough for Now", stop}, {L"All Finished", done}});
    else show_prompt(std::move(c), {{L"Done", done}, {L"Extend 15 min", extend}, {L"Not Finished", stop}});
}

void AppWindow::prompt_paused() {
    const ActiveSession& s = sched_.session();
    PromptCard c{};
    c.kind = "paused";
    c.badge = L"Paused";
    c.meta = to_wide(dur_text(std::max(1, s.remaining_seconds / 60)) + " left");
    c.title = to_wide(s.title);
    if (!s.tiny_action.empty()) c.line = L"Next step: " + to_wide(s.tiny_action);
    if (session_guards(s)) c.line2 = L"Blocking is on again.";
    c.repeat_sec = 60;
    show_prompt(std::move(c), {{L"Resume", [this]() { sched_.resume(); }},
                               {L"Stop for Now", [this]() { finish_block(false); }}});
}

void AppWindow::prompt_what_next() {
    const int64_t now_s = now_epoch();
    const auto next = planner_.next(now_s);
    const auto idea = sched_.pick_free_time_suggestion(suggestion_idx_ = SchedulerEngine::random_pick());
    const bool fun = idea.has_value();
    PromptCard c{};
    c.kind = "next";
    c.badge = L"Block Over";
    c.title = L"Take a Break?";
    if (next) c.line = L"Next: " + to_wide(next->item.title) + (next->start_epoch_s > 0 && !next->missed ? L" at " + to_wide(clock_of(next->start_epoch_s)) : L"");
    if (fun) c.line2 = L"From the shelf: " + to_wide(idea->title + (idea->progress_cursor.empty() ? "" : ", " + idea->progress_cursor));
    std::vector<std::pair<std::wstring, std::function<void()>>> b;
    b.emplace_back(L"Break 10 min", [this]() {
        break_until_s_ = now_epoch() + 600;
        time_check_.wait_until(break_until_s_);
    });
    if (next) b.emplace_back(L"Start Next", [this, n = *next]() { start_next(n, false); });
    else b.emplace_back(L"Choose Next…", [this]() { open_plan(false); });
    if (fun) {
        b.emplace_back(L"Create Block…", [this, item = *idea]() { open_block_from(item); });
    }
    b.emplace_back(L"Free Time", [this]() { free_time(); });
    if (sched_.can_undo_complete()) {
        b.emplace_back(L"Undo", [this]() { undo_finish(); });
        c.last_in_corner = true;
    }
    show_prompt(std::move(c), std::move(b));
}

// After a break, or after a while without a block.
void AppWindow::prompt_start_something(bool after_break) {
    const auto next = planner_.next(now_epoch());
    PromptCard c{};
    c.kind = after_break ? "break" : "time";
    c.badge = after_break ? L"Break Over" : L"Time Check";
    const std::string used = dur_text(time_check_.used_sec() / 60) + " without a block";
    c.meta = to_wide(after_break ? (next ? when_text(*next) : std::string()) : used);
    c.title = next ? to_wide(next->item.title) : L"What’s Next?";
    if (next && !next->item.step.empty()) c.line = L"First 5 min: " + to_wide(next->item.step);
    if (const std::string at = time_check_.mostly(); !after_break && !at.empty()) c.line2 = L"Mostly " + to_wide(at) + L" so far";
    c.repeat_sec = after_break ? 60 : 0;
    std::vector<std::pair<std::wstring, std::function<void()>>> b;
    if (next) {
        b.emplace_back(L"Start", [this, n = *next]() { start_next(n, false); });
        b.emplace_back(L"Start 5 min", [this, n = *next]() { start_next(n, true); });
    } else {
        b.emplace_back(L"Choose Next…", [this]() { open_plan(false); });
    }
    if (after_break) {
        b.emplace_back(L"5 More Minutes", [this]() {
            break_until_s_ = now_epoch() + 300;
            time_check_.wait_until(break_until_s_);
        });
    }
    b.emplace_back(L"Free Time 1 h", [this]() { free_time(); });
    show_prompt(std::move(c), std::move(b));
}

// What was due while Lucent was closed or the computer slept. Within the last hour: its own reminder. When
// something is older than that, one card for all of it, which comes back until it is answered.
void AppWindow::take_missed(MissedRemindersResult missed) {
    std::erase_if(missed.stale, [this](const ReminderEvent& e) { // its own reminder is still up, or waits its turn
        return (reminder_win_.is_visible() && same_source(reminder_win_.current(), e)) ||
               std::any_of(pending_reminders_.begin(), pending_reminders_.end(), [&](const ReminderEvent& r) { return same_source(r, e); });
    });
    if (missed.stale.empty()) {
        dispatch_reminders(missed.fire_now);
        return;
    }
    for (auto* list : {&missed.stale, &missed.fire_now}) {
        for (auto& e : *list) add_once(missed_, std::move(e));
    }
    std::stable_sort(missed_.begin(), missed_.end(), [](const ReminderEvent& a, const ReminderEvent& b) { return a.fire_epoch_s < b.fire_epoch_s; });
}

void AppWindow::save_waiting() {
    std::vector<ReminderEvent> list(missed_);
    for (const auto& e : pending_reminders_) list.push_back(e);
    if (reminder_win_.is_visible() && reminder_win_.card().kind.empty()) list.push_back(reminder_win_.current());
    const auto keep = [this](const char* key, std::string text, std::string& saved) {
        if (text != saved && db_.save_app_state(key, text)) saved = std::move(text);
    };
    keep("reminders", reminders_to_text(list), saved_waiting_);
    keep("reminders_after_block", reminders_to_text(after_this_), saved_after_this_);

    std::string p;
    const auto num = [&](const char* k, int64_t v) { if (v > 0) p += (p.empty() ? "{\"" : ",\"") + std::string(k) + "\":" + std::to_string(v); };
    const int64_t now_s = now_epoch();
    num("break_until", break_until_s_);
    num("utility_until", utility_unlock_until_epoch_ > now_s ? utility_unlock_until_epoch_ : 0);
    num("plan_after", plan_after_s_ > now_s ? plan_after_s_ : 0);
    num("plan_later", plan_later_);
    int64_t day = 0;
    if (plan_later_ > 0 && parse_day_key(plan_later_day_, day)) num("plan_later_day", day);
    num("ask_next_at", ask_next_ ? ask_next_at_ : 0);
    keep("prompts", p.empty() ? p : p + "}", saved_prompts_);
}

void AppWindow::load_waiting() {
    const int64_t now_s = now_epoch();
    saved_waiting_ = db_.load_app_state("reminders");
    saved_after_this_ = db_.load_app_state("reminders_after_block");
    saved_prompts_ = db_.load_app_state("prompts");
    last_seen_s_ = std::strtoll(db_.load_app_state("last_seen").c_str(), nullptr, 10);
    MissedRemindersResult back{};
    for (auto& e : sched_.reminders_from_text(saved_waiting_)) (now_s - e.fire_epoch_s <= 3600 ? back.fire_now : back.stale).push_back(std::move(e));
    dispatch_reminders(back.fire_now);
    take_missed({{}, std::move(back.stale)});
    after_this_ = sched_.reminders_from_text(saved_after_this_);

    const auto num = [this](const char* k) { return static_cast<int64_t>(text::json_number(saved_prompts_, k, true).value_or(0.0)); };
    break_until_s_ = num("break_until");
    if (break_until_s_ > 0) time_check_.wait_until(break_until_s_);
    utility_unlock_until_epoch_ = num("utility_until");
    plan_after_s_ = num("plan_after");
    if (plan_later_ = static_cast<int>(num("plan_later")); plan_later_ > 0) plan_later_day_ = day_key(num("plan_later_day"));
    ask_next_at_ = num("ask_next_at");
    ask_next_ = ask_next_at_ > 0 && now_s - ask_next_at_ < kAskNextSec;
}

void AppWindow::start_waiting() {
    const ReminderEvent ev = after_this_.front();
    after_this_.erase(after_this_.begin());
    if (sched_.day_bucket(ev.fire_epoch_s) != sched_.day_bucket(now_epoch())) { // the last block was answered on another day
        take_missed({{}, {ev}});
        return;
    }
    if (!ev.is_habit) {
        const auto t = db_.get_task(ev.source_id);
        if (!t || task_completed_for_day(*t, sched_.day_bucket(now_epoch()))) return;
    }
    ask_next_ = false;
    if (start_reminder(ev, /*tiny=*/false, /*over_strict=*/false)) play_pad_preview(ev.pad);
}
namespace {

// "Also: B, C and 2 more"
std::wstring also_line(const std::vector<std::string>& titles) {
    if (titles.size() < 2) return {};
    std::string out = "Also: " + titles[1];
    if (titles.size() > 2) out += ", " + titles[2];
    if (titles.size() > 3) out += " and " + std::to_string(titles.size() - 3) + " more";
    return PlatformWin::to_wide(out);
}

} // namespace

void AppWindow::prompt_missed() {
    const std::string today = sched_.day_bucket(now_epoch());
    std::erase_if(missed_, [&](const ReminderEvent& e) { // done or deleted since
        const auto t = e.is_habit ? std::nullopt : db_.get_task(e.source_id);
        return !e.is_habit && (!t || task_completed_for_day(*t, today));
    });
    const std::vector<ReminderEvent> list = missed_; // they stay there until a button is pressed
    if (list.empty()) return;
    std::vector<std::string> titles;
    for (const auto& e : list) titles.push_back(e.title);
    const ReminderEvent first = list.front();
    PromptCard c{};
    c.kind = "missed";
    c.badge = L"Missed";
    c.meta = to_wide(missed_when(first.fire_epoch_s, now_epoch()));
    c.title = to_wide(first.title);
    c.line2 = also_line(titles);
    if (const std::string step = first_step(first.tiny_action); !step.empty()) c.line = L"First 5 min: " + to_wide(step);
    const auto answered = [this](const std::vector<ReminderEvent>& these) {
        std::erase_if(missed_, [&](const ReminderEvent& e) {
            return std::any_of(these.begin(), these.end(), [&](const ReminderEvent& r) { return r.id == e.id || same_source(r, e); });
        });
    };
    // Starting one leaves the others for after it
    show_prompt(std::move(c), {{L"Start", [this, answered, first]() { answered({first}); handle_reminder_action(first, ReminderAction::StartAndLaunch); }},
                               {L"Plan Today…", [this, answered, list]() { answered(list); open_plan(false); }},
                               {L"Not Now", [answered, list]() { answered(list); }}});
}

void AppWindow::start_due(const PlanItem& item, bool tiny) {
    if (item.is_task && !item.step.empty()) start_task_session(item.id, tiny, item.launch_target);
    else start_item(item, tiny);
}

void AppWindow::prompt_due(const std::vector<PlanItem>& due) {
    std::vector<std::string> titles;
    for (const auto& i : due) titles.push_back(i.title);
    const PlanItem first = due.front();
    PromptCard c{};
    c.kind = "due";
    const int64_t today = logical_today(now_epoch());
    c.badge = first.due_day < day_key(today) ? L"Overdue" : first.due_day == day_key(today) ? L"Due Today" : L"Due Tomorrow";
    if (due.size() > 1) c.meta = std::to_wstring(due.size()) + L" things";
    c.title = to_wide(first.title);
    c.line2 = also_line(titles);
    if (!first.step.empty()) c.line = L"First 5 min: " + to_wide(first.step);
    show_prompt(std::move(c), {{L"Start", [this, first]() { start_due(first, false); }},
                               {L"Start 5 min", [this, first]() { start_due(first, true); }},
                               {L"Plan Today…", [this]() { open_plan(false); }},
                               {L"Not Now", []() {}}});
}

// Once a second: shows the one prompt that is due, if nothing else is asking.
void AppWindow::offer_prompts(int64_t now_s, uint32_t idle_s, int passed_s, bool asleep) {
    check_plan_window();
    const ActiveSession& s = sched_.session();
    if (s.active) break_until_s_ = 0;
    // Resumed or ended in Lucent itself: the card has nothing left to ask
    if (reminder_win_.is_visible() && reminder_win_.card().kind == "paused" && !(s.active && !s.running && !s.soft_ended)) {
        reminder_win_.hide_reminder();
        show_next_queued_reminder();
    }
    bool asking = reminder_win_.is_visible() || plan_open_;
    {
        // Away as for limits: some minutes without input, unless a video plays. A block card in front hides what is under it
        const bool away = asleep || live_snap_.is_afk || (guard_overlay_.is_visible() && idle_s >= static_cast<uint32_t>(settings_.afk_threshold_sec));
        const auto doing = TimeCheck::doing(settings_.off_duty || !settings_.time_checks, sched_.guarded(), away, asking);
        std::string place = live_snap_.domain;
        const std::string app = live_snap_.target().app_exe;
        if (place.empty()) place = app.substr(0, app.rfind('.'));
        if (text::to_lower_ascii(place) == "lucent") place.clear();
        time_check_due_ = time_check_.on_time(now_s, passed_s, doing, place) || (time_check_due_ && doing != TimeCheck::Doing::Rest && !time_check_.long_away());
        if (time_check_.long_away() && reminder_win_.is_visible() && reminder_win_.card().kind == "time") { // about time before the break
            reminder_win_.hide_reminder();
            asking = plan_open_;
        }
    }
    if (asking || modal_ == ModalKind::PauseBlock || modal_ == ModalKind::EmergencyExit) return;

    if (!s.active && !after_this_.empty()) return start_waiting();
    if (s.active && s.soft_ended) return prompt_block_end();
    if (s.active) {
        if (!s.running && !session_on_pause(s)) prompt_paused();
        return;
    }
    const bool here = idle_s < kPresentSec;
    const bool plan_due = settings_.morning_plan && settings_.plan_day != sched_.day_bucket(now_s);
    if (const std::string today = sched_.day_bucket(now_s); today != plan_later_day_) {
        plan_later_day_ = today;
        plan_later_ = 0;
    }
    if (plan_due && !settings_.off_duty && now_s >= plan_after_s_ && here && modal_ == ModalKind::None) return open_plan(/*cover=*/true);
    // What was missed and what is due are told on a day off too
    if (here && break_until_s_ == 0 && modal_ == ModalKind::None) {
        if (!missed_.empty()) return prompt_missed();
        if (due_checked_min_ != now_s / 60) {
            due_checked_min_ = now_s / 60;
            if (const auto due = planner_.due_now(now_s); !due.empty()) {
                planner_.mark_due(due, now_s);
                return prompt_due(due);
            }
        }
    }
    if (settings_.off_duty) {
        ask_next_ = false;
        break_until_s_ = 0;
        return;
    }
    if (break_until_s_ > 0) {
        if (now_s >= break_until_s_) {
            const bool slept_through = now_s - break_until_s_ >= kBreakLateSec;
            break_until_s_ = 0;
            if (!slept_through) prompt_start_something(/*after_break=*/true);
        }
        return;
    }
    if (ask_next_) {
        ask_next_ = false;
        return prompt_what_next();
    }
    if (time_check_due_ && here) {
        time_check_due_ = false;
        prompt_start_something(/*after_break=*/false);
    }
}

} // namespace lucent::win
