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
constexpr float kPlanRowH = 52.0f;
constexpr float kStepRowH = 42.0f;
constexpr float kFieldRowH = 34.0f;
constexpr float kLabelRow = 19.0f;
constexpr uint32_t kPresentSec = 60;       // input this recent: somebody is there
constexpr uint32_t kAtComputerSec = 1200;  // a video needs no input, so time counts for longer
constexpr size_t kTodoRows = 4;

bool blank(const std::wstring& s) { return text::trim_ascii(PlatformWin::to_utf8(s)).empty(); }
std::string typed(const std::wstring& s) { return text::trim_ascii(PlatformWin::to_utf8(s)); }

std::string clock_of(int64_t epoch_s) {
    return hhmm_of(static_cast<int>((epoch_s - local_epoch_at(local_day_of(epoch_s), 0)) / 60));
}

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
    // The plan showed these already
    std::erase_if(missed_, [](const ReminderEvent& e) { return !e.is_habit; });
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
    if (days_off_.left <= 0) return;
    const int64_t now_s = now_epoch();
    sched_.stop_active(now_s, /*log_partial=*/true);
    db_.set_day_off(sched_.day_bucket(now_s), true);
    settings_.off_duty = true;
    settings_.off_duty_day = sched_.day_bucket(now_s);
    reload_cache();
    plan_done();
}

bool AppWindow::parking_costs_a_day() const noexcept {
    const ActiveSession& s = sched_.session();
    const bool working = s.active && s.bucket == LifeBucket::Work && s.source_kind != "habit" && s.elapsed_seconds >= 180;
    return !days_off_.worked_today && !working && !settings_.off_duty;
}

std::wstring AppWindow::next_day_off_text() const {
    return days_off_.work_days_to_next == 1 ? L"1 more working day earns one"
                                            : std::to_wstring(days_off_.work_days_to_next) + L" more working days earn one";
}

void AppWindow::draw_plan(float w, float h) {
    if (plan_gen_ != data_gen_) refresh_plan();
    const float col_w = std::min(w - 48.0f, 720.0f);
    const float l = std::floor((w - col_w) * 0.5f), r = l + col_w;
    const bool roomy = h > 760.0f;
    float y = roomy ? 56.0f : 20.0f;
    const int64_t now_s = now_epoch();

    draw_text(L"Plan Today", D2D1::RectF(l, y, r, y + 30.0f), fmt_h1_.Get(), kTextPrimary);
    draw_text(to_wide(short_date(logical_today(now_s), logical_today(now_s))), D2D1::RectF(r - 160.0f, y, r, y + 30.0f), fmt_small_right_.Get(), kTextMuted);
    y += 30.0f;
    draw_text(L"Choose up to three things. Each becomes a block with a time.", D2D1::RectF(l, y, r, y + 20.0f), fmt_small_.Get(), kTextSecondary);
    y += 20.0f + kSectionSpacing;
    y = draw_capture(l, y, r) + kSectionSpacing;

    // Footer: what leaves the plan on the left, what completes it on the right
    const float fy = h - (roomy ? 40.0f : 14.0f) - kButtonH;
    brush_->SetColor(kSidebarBorder);
    dc_->DrawLine(D2D1::Point2F(l, fy - 14.0f), D2D1::Point2F(r, fy - 14.0f), brush_.Get(), 1.0f);

    // The list scrolls between the two
    const float msg_h = plan_msg_.empty() ? 0.0f : 32.0f + kLargeSpacing;
    content_clip_ = D2D1::RectF(l, y, r, std::max(y + 60.0f, fy - 14.0f - kLargeSpacing - msg_h));
    viewport_height_ = content_clip_.bottom - content_clip_.top;
    dc_->PushAxisAlignedClip(D2D1::RectF(l - 3.0f, content_clip_.top - 2.0f, r + 3.0f, content_clip_.bottom + 2.0f), D2D1_ANTIALIAS_MODE_ALIASED);
    clipping_hits_ = true;
    const float top = content_clip_.top - scroll_y_;
    const float end = draw_plan_rows(l, top, r);
    clipping_hits_ = false;
    dc_->PopAxisAlignedClip();
    content_height_ = end - top;
    if (const float most = std::max(0.0f, content_height_ - viewport_height_); scroll_target_ > most) scroll_target_ = most;
    draw_scrollbar(content_clip_);

    if (!plan_msg_.empty()) draw_inline_message(D2D1::RectF(l, fy - 14.0f - kLargeSpacing - 32.0f, r, fy - 14.0f - kLargeSpacing), plan_msg_, 1);

    const bool picked = !plan_picks_.empty();
    const bool ready = picked || !plan_today_.empty();
    if (plan_cover_) {
        draw_button(D2D1::RectF(l, fy, l + 80.0f, fy + kButtonH), L"Day Off", "pl_off", 0, [this]() { take_day_off(); }, days_off_.left > 0);
        const std::wstring left = days_off_.left > 0 ? std::to_wstring(days_off_.left) + (days_off_.left == 1 ? L" day off left" : L" days off left") : next_day_off_text();
        draw_text(left, D2D1::RectF(l + (plan_later_ < kMaxLater ? 214.0f : 94.0f), fy, r - 248.0f, fy + kButtonH), fmt_small_.Get(), kTextMuted);
        if (plan_later_ < kMaxLater) {
            draw_button(D2D1::RectF(l + 88.0f, fy, l + 200.0f, fy + kButtonH), L"In 30 Minutes", "pl_later", 0, [this]() {
                ++plan_later_;
                plan_after_s_ = now_epoch() + kLaterMinutes * 60;
                close_plan();
                show_next_queued_reminder();
            });
        }
    } else {
        draw_button(D2D1::RectF(l, fy, l + 80.0f, fy + kButtonH), L"Cancel", "pl_cancel", 0, [this]() { close_plan(); });
    }
    draw_button(D2D1::RectF(r - 136.0f, fy, r, fy + kButtonH), picked || !ready ? L"Start First Block" : L"Start Next Block", "pl_start", 1,
                [this]() { plan_commit(true); }, ready);
    draw_button(D2D1::RectF(r - 240.0f, fy, r - 144.0f, fy + kButtonH), L"Save Plan", "pl_save", 0, [this]() { plan_commit(false); }, ready);
}

float AppWindow::draw_plan_rows(float l, float y, float r) {
    if (!plan_items_.empty()) {
        draw_text(L"To Do", D2D1::RectF(l, y, r, y + 22.0f), fmt_h2_.Get(), kTextPrimary);
        y += 22.0f + kMediumSpacing;
    }
    for (const PlanItem& it : plan_items_) {
        const auto pick = std::find_if(plan_picks_.begin(), plan_picks_.end(), [&](const PlanPick& p) { return p.id == it.id; });
        const bool on = pick != plan_picks_.end();
        const size_t nth = static_cast<size_t>(pick - plan_picks_.begin());
        const bool asks = plan_step_id_ == it.id;
        const D2D1_RECT_F row = D2D1::RectF(l, y, r, y + kPlanRowH + (asks ? kStepRowH : 0.0f));
        const D2D1_RECT_F head = D2D1::RectF(l, y, r, y + kPlanRowH);
        const std::string rid = "pr_" + it.id;
        const uint64_t hk = hash_cstr(rid.c_str());
        draw_glass_well(row, on, kCornerRadius);
        if (const float hv = hover_amount(hk); hv > 0.01f) {
            brush_->SetColor(rgba(214, 238, 255, 0.06f * hv));
            dc_->FillRoundedRectangle(D2D1::RoundedRect(row, kCornerRadius, kCornerRadius), brush_.Get());
        }
        if (focused_btn_hash_ == hk) {
            brush_->SetColor(kFocusRing);
            dc_->DrawRoundedRectangle(inset_rrect(row, kCornerRadius, 2.0f), brush_.Get(), 2.0f);
        }
        const D2D1_RECT_F hit = clip_hit_rect(head);
        if (hit.right > hit.left) buttons_.push_back(HitButton{hit, hk, [this, id = it.id]() { plan_toggle(id); }, true}); // its controls lie on top

        // The marker holds the order things were chosen in
        const D2D1_POINT_2F c = D2D1::Point2F(l + 25.0f, y + kPlanRowH * 0.5f);
        brush_->SetColor(on ? kAccentCyan : kTextMuted);
        if (on) {
            dc_->FillEllipse(D2D1::Ellipse(c, 11.0f, 11.0f), brush_.Get());
            draw_text(std::to_wstring(nth + 1), D2D1::RectF(c.x - 11.0f, c.y - 11.0f, c.x + 11.0f, c.y + 11.0f), fmt_small_center_.Get(), kBgBottom);
        } else {
            dc_->DrawEllipse(D2D1::Ellipse(c, 10.5f, 10.5f), brush_.Get(), 1.2f);
        }

        const D2D1_RECT_F del = centered_in_row(head, r - kRowPadX, kRowButtonH, kRowButtonH);
        draw_button_dyn(del, L"×", "px_" + it.id, 6, [this, it]() { drop_item(it); });
        float right = del.left - kLargeSpacing;
        if (on) {
            constexpr float bw = 40.0f, cw = 62.0f;
            float x = right - cw - (bw + 4.0f) * 4.0f;
            const float seg = x;
            const bool typing = plan_minutes_id_ == it.id && focused_field_ == TextFieldId::PlanMinutes;
            const bool usual = std::find(std::begin(kPlanMinutes), std::end(kPlanMinutes), pick->minutes) != std::end(kPlanMinutes);
            for (const int m : kPlanMinutes) {
                draw_button_dyn(centered_in_row(head, x + bw, bw, kRowButtonH), std::to_wstring(m), "pm_" + std::to_string(m) + it.id, pick->minutes == m && !typing ? 5 : 0,
                                [this, id = it.id, m]() {
                    if (focused_field_ == TextFieldId::PlanMinutes) focused_field_ = TextFieldId::None;
                    for (auto& p : plan_picks_) if (p.id == id) p.minutes = m;
                    refresh_plan();
                });
                x += bw + 4.0f;
            }
            // Any other length, for today only: what is saved with the item stays
            const D2D1_RECT_F mr = centered_in_row(head, right, cw, kRowButtonH);
            if (typing) {
                draw_suffix_field(mr, TextFieldId::PlanMinutes, in_plan_minutes_, L"min");
            } else {
                draw_button_dyn(mr, usual ? std::wstring(L"Custom") : std::to_wstring(pick->minutes) + L" min", "pmc_" + it.id, usual ? 0 : 5,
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
            const D2D1_RECT_F tr = centered_in_row(head, seg - 8.0f, 78.0f, kRowButtonH);
            if (plan_time_id_ == it.id && focused_field_ == TextFieldId::PlanTime) {
                draw_text_input(tr, TextFieldId::PlanTime, in_plan_time_, L"09:00");
            } else {
                draw_button_dyn(tr, to_wide(time), "pt_" + it.id, 0, [this, id = it.id, at = nth < plan_slots_.size() ? plan_slots_[nth] : 0]() {
                    plan_time_id_ = id;
                    in_plan_time_ = to_wide(clock_of(at));
                    focused_field_ = TextFieldId::PlanTime;
                    focused_btn_hash_ = 0;
                    select_all_text();
                });
            }
            right = tr.left - kLargeSpacing;
        }
        const float tx = l + 48.0f;
        draw_text(to_wide(it.title), D2D1::RectF(tx, y + 7.0f, right, y + 27.0f), on ? fmt_body_bold_.Get() : fmt_body_.Get(), kTextPrimary);
        const bool due = !it.due_day.empty();
        const float note_w = std::ceil(measure_text_w(to_wide(it.note), fmt_small_.Get())) + 14.0f;
        draw_text(to_wide(it.note), D2D1::RectF(tx, y + 27.0f, std::min(right, tx + note_w), y + 45.0f), fmt_small_.Get(), due ? kAccentAmber : kTextMuted);
        const std::wstring step = asks ? std::wstring(L"First 5-minute step:") : it.step.empty() ? std::wstring(L"No first step yet") : to_wide(it.step);
        if (tx + note_w < right) draw_text(step, D2D1::RectF(tx + note_w, y + 27.0f, right, y + 45.0f), fmt_small_.Get(), kTextMuted);
        if (asks) {
            scroll_into_view(row.top, row.bottom + 4.0f);
            const float sy = head.bottom - 2.0f;
            draw_text_input(D2D1::RectF(tx, sy, r - kRowPadX - 80.0f - 8.0f, sy + 32.0f), TextFieldId::PlanStep, in_plan_step_, L"First 5-minute step");
            draw_button(D2D1::RectF(r - kRowPadX - 80.0f, sy, r - kRowPadX, sy + 32.0f), L"Set Step", "pl_step", 0, [this]() { save_plan_step(); }, !blank(in_plan_step_));
        }
        y = row.bottom + kRowGap;
    }
    if (!plan_today_.empty()) {
        if (!plan_items_.empty()) y += kMediumSpacing;
        draw_text(L"Already Planned", D2D1::RectF(l, y, r, y + 22.0f), fmt_h2_.Get(), kTextPrimary);
        y += 22.0f + kMediumSpacing;
        for (const NextUp& b : plan_today_) {
            const D2D1_RECT_F row = D2D1::RectF(l, y, r, y + 36.0f);
            draw_text(to_wide(clock_of(b.start_epoch_s)), D2D1::RectF(l + kRowPadX, y, l + 64.0f, row.bottom), fmt_mono_.Get(), kTextMuted);
            draw_text(to_wide(b.item.title), D2D1::RectF(l + 68.0f, y, r - 160.0f, row.bottom), fmt_body_.Get(), kTextSecondary);
            draw_text(b.missed ? std::wstring(L"Missed") : to_wide(dur_text(b.item.minutes)), D2D1::RectF(r - 150.0f, y, r - kRowPadX, row.bottom),
                      fmt_small_right_.Get(), b.missed ? kAccentAmber : kTextMuted);
            y = row.bottom;
        }
    }
    if (plan_items_.empty() && plan_today_.empty()) {
        draw_placeholder_message(D2D1::RectF(l, y, r, y + 110.0f), L"Nothing is waiting", L"Add one thing above to begin.", L"", nullptr, {});
        y += 110.0f;
    }
    return y;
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

float AppWindow::draw_capture(float l, float y, float r) {
    draw_text(L"Add something to do, with “by Friday” or “by tomorrow” if it is due", D2D1::RectF(l, y, r, y + 17.0f), fmt_small_.Get(), kTextSecondary);
    y += kLabelRow;
    draw_text_input(D2D1::RectF(l, y, r - 78.0f, y + kFieldRowH), TextFieldId::Capture, in_capture_, L"Finish lab report by Friday");
    const bool has_title = !blank(in_capture_);
    draw_button(D2D1::RectF(r - 70.0f, y, r, y + kFieldRowH), L"Add", "cap_add", 0, [this]() { capture_enter(/*from_button=*/true); }, has_title);
    y += kFieldRowH;
    if (!has_title) return y;
    y += kMediumSpacing;
    draw_text(L"First 5-minute step", D2D1::RectF(l, y, r - 170.0f, y + 17.0f), fmt_small_.Get(), kTextSecondary);
    const int64_t today = logical_today(now_epoch());
    if (const QuickEntry e = parse_quick_entry(typed(in_capture_), today); !e.due_day.empty()) {
        draw_text(to_wide(due_label(e.due_day, today)), D2D1::RectF(r - 160.0f, y, r, y + 17.0f), fmt_small_right_.Get(), kAccentAmber);
    }
    y += kLabelRow;
    draw_text_input(D2D1::RectF(l, y, r, y + kFieldRowH), TextFieldId::CaptureStep, in_capture_step_, L"Open the document and write the title");
    return y + kFieldRowH;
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

float AppWindow::draw_todo_card(D2D1_RECT_F view, float y) {
    refresh_todo();
    const size_t shown = std::min(todo_items_.size(), kTodoRows);
    const bool more = todo_items_.size() > shown;
    const float capture_h = kLabelRow + kFieldRowH + (blank(in_capture_) ? 0.0f : kMediumSpacing + kLabelRow + kFieldRowH);
    float rows_h = static_cast<float>(shown) * (kPlanRowH + kRowGap);
    constexpr float kOpenPad = 10.0f;
    const float steps_w = view.right - view.left - kCardPadding * 2.0f - 88.0f;
    const auto open_h = [&](const PlanItem& it, const std::vector<std::string>& steps) { return steps_open_ == it.id ? std::max(kRowButtonH, step_lines_height(steps, steps_w)) + kOpenPad : 0.0f; };
    for (size_t i = 0; i < shown; ++i) rows_h += open_h(todo_items_[i], checklist::steps_of(todo_items_[i].step, todo_items_[i].more));
    const D2D1_RECT_F c = D2D1::RectF(view.left, y, view.right, y + kCardHeaderH + capture_h + (shown > 0 ? kLargeSpacing + rows_h - kRowGap : 0.0f) + (more ? 26.0f : 0.0f) + kCardPadding);
    draw_glass_card(c);
    draw_text(L"To Do", card_title_band(c, c.left + kCardPadding, c.right - kCardPadding), fmt_h2_.Get(), kTextPrimary);
    const float l = c.left + kCardPadding, r = c.right - kCardPadding;
    if (focused_field_ == TextFieldId::Capture || focused_field_ == TextFieldId::CaptureStep) scroll_into_view(c.top, c.top + kCardHeaderH + capture_h + kCardPadding);
    float cy = draw_capture(l, c.top + kCardHeaderH, r) + kLargeSpacing;
    for (size_t i = 0; i < shown; ++i) {
        const PlanItem it = todo_items_[i];
        const auto steps = checklist::steps_of(it.step, it.more);
        const D2D1_RECT_F row = D2D1::RectF(l, cy, r, cy + kPlanRowH);
        const float below = open_h(it, steps);
        draw_glass_well(D2D1::RectF(l, cy, r, row.bottom + below), false, kCornerRadius);
        const D2D1_RECT_F del = centered_in_row(row, row.right - kRowPadX, kRowButtonH, kRowButtonH);
        const D2D1_RECT_F go = centered_in_row(row, del.left - kRowBtnGap, 58.0f, kRowButtonH);
        const D2D1_RECT_F five = centered_in_row(row, go.left - kRowBtnGap, 54.0f, kRowButtonH);
        draw_button_dyn(del, L"×", "tx_" + it.id, 6, [this, it]() { drop_item(it); });
        draw_button_dyn(go, L"Start", "tw_" + it.id, 0, [this, it]() { start_item(it, false); });
        draw_button_dyn(five, L"5 min", "tv_" + it.id, 0, [this, it]() { start_item(it, true); });
        const bool narrow = r - l < 480.0f;
        const D2D1_RECT_F stp = centered_in_row(row, five.left - kRowBtnGap, narrow ? 40.0f : 74.0f, kRowButtonH);
        if (steps.empty()) draw_button_dyn(stp, narrow ? L"+" : L"Steps…", "stp_" + it.id, 0, [this, it]() { edit_plan_item(it); });
        else draw_steps_button(stp, it.id, steps.size(), narrow);
        if (below > 0.0f) {
            draw_step_lines(l + 8.0f, row.bottom, r - 80.0f, steps);
            draw_button_dyn(D2D1::RectF(r - kRowPadX - 56.0f, row.bottom, r - kRowPadX, row.bottom + kRowButtonH), L"Edit…", "ty_" + it.id, 0, [this, it]() { edit_plan_item(it); });
        }
        const float tr = stp.left - kLargeSpacing, tx = row.left + kRowPadX;
        draw_text(to_wide(it.title), D2D1::RectF(tx, row.top + 7.0f, tr, row.top + 27.0f), fmt_body_.Get(), kTextPrimary);
        const float nw = std::ceil(measure_text_w(to_wide(it.note), fmt_small_.Get())) + 14.0f;
        draw_text(to_wide(it.note), D2D1::RectF(tx, row.top + 27.0f, std::min(tr, tx + nw), row.top + 45.0f), fmt_small_.Get(), it.due_day.empty() ? kTextMuted : kAccentAmber);
        if (!it.step.empty() && tx + nw < tr) draw_text(to_wide(it.step), D2D1::RectF(tx + nw, row.top + 27.0f, tr, row.top + 45.0f), fmt_small_.Get(), kTextMuted);
        cy = row.bottom + below + kRowGap;
    }
    if (more) {
        draw_text(std::to_wstring(todo_items_.size() - shown) + L" more in Plan Today", D2D1::RectF(l, cy, r, cy + 18.0f), fmt_small_.Get(), kTextMuted);
    }
    return c.bottom;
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
    ask_next_ = ask_next_ || sched_.session().source_kind != "habit";
    pause_until_s_ = 0;
    std::vector<ReminderEvent> after;
    if (done) {
        after = sched_.complete_block(now_s);
        ++telemetry_.shipped_blocks_total;
        telemetry_dirty_ = true;
        persist_telemetry();
    } else {
        sched_.stop_active(now_s, /*log_partial=*/true);
    }
    reload_cache();
    dispatch_reminders(after);
}

void AppWindow::cancel_block() {
    const int minutes = sched_.session().elapsed_seconds >= 180 ? sched_.session().elapsed_seconds / 60 : 0; // logged from 3 min on
    if (!sched_.cancel_active(now_epoch())) return;
    pause_until_s_ = 0;
    reload_cache();
    show_toast(minutes > 0 ? L"Block cancelled. Its " + std::to_wstring(minutes) + L" min still count." : std::wstring(L"Block cancelled"));
}

void AppWindow::pause_for(int minutes) {
    if (!sched_.pause()) {
        show_toast(L"A Lockdown block cannot be paused.");
        return;
    }
    pause_until_s_ = now_epoch() + minutes * 60;
    refresh_sightline();
    request_redraw();
}

void AppWindow::open_pause() {
    if (session_is_locked(sched_.session())) {
        show_toast(L"A Lockdown block cannot be paused.");
        return;
    }
    if (in_tray_) restore_from_tray();
    open_modal(ModalKind::PauseBlock);
    pause_minutes_ = 10;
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
    c.title = to_wide(s.title);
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
    c.repeat_sec = 60;
    show_prompt(std::move(c), {{L"Resume", [this]() { pause_until_s_ = 0; sched_.resume(); }},
                               {L"5 More Minutes", [this]() { pause_until_s_ = now_epoch() + 300; }},
                               {L"Stop for Now", [this]() { finish_block(false); }}});
}

void AppWindow::prompt_what_next() {
    const int64_t now_s = now_epoch();
    const auto next = planner_.next(now_s);
    const auto idea = sched_.pick_free_time_suggestion(/*prefer_fun=*/true, 60, suggestion_idx_);
    const bool fun = idea && idea->bucket != LifeBucket::Work;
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
    if (next && !next->item.step.empty()) c.line2 = L"First 5 min: " + to_wide(next->item.step);
    if (const std::string at = time_check_.mostly(); !after_break && !at.empty()) c.line = L"Mostly " + to_wide(at) + L" so far";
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
// something is older than that, one card for all of it.
void AppWindow::take_missed(MissedRemindersResult missed) {
    if (missed.stale.empty()) {
        dispatch_reminders(missed.fire_now);
        return;
    }
    for (auto* list : {&missed.stale, &missed.fire_now}) {
        for (auto& e : *list) missed_.push_back(std::move(e));
    }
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
    const std::vector<ReminderEvent> list = std::exchange(missed_, {});
    if (list.empty()) return;
    std::vector<std::string> titles;
    for (const auto& e : list) titles.push_back(e.title);
    const ReminderEvent first = list.front();
    PromptCard c{};
    c.kind = "missed";
    c.badge = L"Missed Today";
    c.meta = to_wide(first.trigger_reason);
    c.title = to_wide(first.title);
    c.line = also_line(titles);
    if (const std::string step = first_step(first.tiny_action); !step.empty()) c.line2 = L"First 5 min: " + to_wide(step);
    show_prompt(std::move(c), {{L"Start", [this, first]() { handle_reminder_action(first, ReminderAction::StartAndLaunch); }},
                               {L"Plan Today…", [this]() { open_plan(false); }},
                               {L"Not Now", []() {}}});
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
    c.line = also_line(titles);
    if (!first.step.empty()) c.line2 = L"First 5 min: " + to_wide(first.step);
    show_prompt(std::move(c), {{L"Start", [this, first]() { start_due(first, false); }},
                               {L"Start 5 min", [this, first]() { start_due(first, true); }},
                               {L"Plan Today…", [this]() { open_plan(false); }},
                               {L"Not Now", []() {}}});
}

// Once a second: shows the one prompt that is due, if nothing else is asking.
void AppWindow::offer_prompts(int64_t now_s, uint32_t idle_s) {
    check_plan_window();
    const ActiveSession& s = sched_.session();
    if (s.active) break_until_s_ = 0;
    const bool asking = reminder_win_.is_visible() || plan_open_;
    if (!asking) {
        const bool quiet = settings_.off_duty || !settings_.time_checks || s.active;
        std::string place = live_snap_.domain;
        if (place.empty()) place = live_snap_.app_exe.substr(0, live_snap_.app_exe.rfind('.'));
        // Watching without touching anything reads as away: it is still the place it was
        if (live_snap_.is_afk || text::to_lower_ascii(place) == "lucent") place.clear();
        time_check_due_ = time_check_.on_second(now_s, quiet, idle_s >= kAtComputerSec, place) || (time_check_due_ && !quiet);
    }
    if (asking || modal_ == ModalKind::PauseBlock || modal_ == ModalKind::EmergencyExit) return;

    if (s.active && s.soft_ended) return prompt_block_end();
    if (s.active) {
        if (!s.running && now_s >= pause_until_s_) prompt_paused(); // also one paused by sleep or a restart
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
            break_until_s_ = 0;
            prompt_start_something(/*after_break=*/true);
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
