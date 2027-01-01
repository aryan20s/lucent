#include "app_window_internal.hpp"
#include "lucent/text_util.hpp"

#include <cstring>
#include <sstream>
#include <tuple>

namespace lucent::win {

using namespace lucent::ui::theme;
using namespace lucent::win::detail;

namespace {

constexpr size_t kMaxText = 120;
constexpr size_t kMaxLongText = 2000; // regexes, app lists and descriptions run longer than names

} // namespace

std::wstring* AppWindow::active_field_buffer() {
    switch (focused_field_) {
    case TextFieldId::BlockTitle:     return &in_block_title_;
    case TextFieldId::BlockTime:      return &in_block_time_;
    case TextFieldId::BlockTiny:      return &in_block_tiny_;
    case TextFieldId::BlockLaunch:    return &in_block_launch_;
    case TextFieldId::ShelfTitle:     return &in_shelf_title_;
    case TextFieldId::ShelfLaunch:    return &in_shelf_launch_;
    case TextFieldId::ShelfProgress:  return &in_shelf_progress_;
    case TextFieldId::ShelfName:      return &in_shelf_name_;
    case TextFieldId::LimitMins:      return &in_limit_mins_;
    case TextFieldId::ExitReason:     return &in_exit_reason_;
    case TextFieldId::MouseCpiInput:  return &in_mouse_cpi_;
    case TextFieldId::ActivityFilter: return &in_activity_filter_;
    case TextFieldId::CategorySearch: return &in_category_search_;
    case TextFieldId::CatRuleName:    return &in_cat_rule_name_;
    case TextFieldId::CatName:        return &in_cat_name_;
    case TextFieldId::AppealReason:   return &in_appeal_reason_;
    case TextFieldId::BlockDuration:  return &in_block_dur_;
    case TextFieldId::RepeatEvery:    return &in_rep_every_;
    case TextFieldId::RepeatCount:    return &in_rep_count_;
    case TextFieldId::QuickTitle:     return &in_quick_title_;
    case TextFieldId::QuickStep:      return &in_quick_step_;
    case TextFieldId::Capture:        return &in_capture_;
    case TextFieldId::CaptureStep:    return &in_capture_step_;
    case TextFieldId::PlanStep:       return &in_plan_step_;
    case TextFieldId::PauseNote:      return &in_pause_note_;
    case TextFieldId::PlanTime:       return &in_plan_time_;
    case TextFieldId::PlanMinutes:    return &in_plan_minutes_;
    case TextFieldId::BlockDescription: return &in_block_desc_;
    case TextFieldId::HoursFrom:      return &in_hours_from_;
    case TextFieldId::HoursTo:        return &in_hours_to_;
    case TextFieldId::HeroStep:       return &in_hero_step_;
    default: return is_step_field(focused_field_) ? step_field_buffer(focused_field_) : rule_field_buffer(focused_field_);
    }
}

void AppWindow::field_text_changed() {
    if (focused_field_ == TextFieldId::ActivityFilter) refresh_activity_summary();
    else if (focused_field_ == TextFieldId::CategorySearch) refresh_category_view();
    else if (focused_field_ == TextFieldId::PlanTime) plan_time_edited();
    else if (focused_field_ == TextFieldId::PlanMinutes) plan_minutes_edited();
    else if (is_step_field(focused_field_)) steps_tail();
    else if (focused_field_ == TextFieldId::HoursFrom || focused_field_ == TextFieldId::HoursTo) task_hours_edited();
    rule_text_edited();
}

void AppWindow::cycle_modal_field(bool reverse) {
    std::vector<TextFieldId> order;
    const auto add_steps = [&]() { for (size_t i = 0; i < in_steps_.size(); ++i) order.push_back(static_cast<TextFieldId>(static_cast<int>(TextFieldId::Step0) + static_cast<int>(i))); };
    const auto add_rules = [&]() { for (const TextFieldId id : shown_rule_fields()) order.push_back(id); };
    if (modal_ == ModalKind::NewBlock) {
        // Top to bottom, as the composer shows them
        order = {TextFieldId::BlockTitle, TextFieldId::BlockDescription};
        if (comp_rep_kind_ == 3) order.push_back(TextFieldId::RepeatEvery);
        if (comp_rep_kind_ != 0 && comp_rep_end_ == 2) order.push_back(TextFieldId::RepeatCount);
        order.push_back(TextFieldId::BlockTime);
        if (comp_dur_custom_) order.push_back(TextFieldId::BlockDuration);
        add_steps();
        if (comp_more_open_) {
            order.push_back(TextFieldId::BlockLaunch);
            if (comp_strict_ != Strictness::L1_Gentle) add_rules();
        }
    } else if (modal_ == ModalKind::NewHabit) {
        order = {TextFieldId::BlockTitle};
        if (comp_habit_trigger_ == TriggerType::Clock) order.push_back(TextFieldId::BlockTime);
        order.insert(order.end(), {TextFieldId::BlockTiny, TextFieldId::BlockLaunch});
    } else if (modal_ == ModalKind::NewShelfItem) {
        order = {TextFieldId::ShelfTitle, TextFieldId::ShelfProgress};
        if (comp_dur_custom_) order.push_back(TextFieldId::BlockDuration);
        add_steps();
        order.push_back(TextFieldId::ShelfLaunch);
    } else if (modal_ == ModalKind::EditShelf) {
        order = {TextFieldId::ShelfName};
    } else if (modal_ == ModalKind::PauseBlock) {
        order = {TextFieldId::PauseNote};
    } else if (modal_ == ModalKind::EmergencyExit && exit_tab_ == 1) {
        order = {TextFieldId::ExitReason};
    } else if (modal_ == ModalKind::CalibrateMouse) {
        order = {TextFieldId::MouseCpiInput};
    } else if (modal_ == ModalKind::EditCategoryRule) {
        order = {TextFieldId::CatRuleName};
        add_rules();
        order.push_back(TextFieldId::CatName);
        if (comp_limited_ && in_limit_mins_ != L"0") order.push_back(TextFieldId::LimitMins);
    } else if (modal_ == ModalKind::CountIdle) {
        add_rules();
    } else if (modal_ == ModalKind::Terminals) {
        order = {TextFieldId::TerminalApps, TextFieldId::TerminalShells};
    } else if (modal_ == ModalKind::GuardAppeal) {
        order = {TextFieldId::AppealReason};
    }
    // One ring: the fields top to bottom, then the footer buttons left to right
    const size_t n = order.size() + footer_btn_hashes_.size();
    if (n == 0) return;
    size_t idx = n;
    if (focused_btn_hash_ != 0) {
        auto b = std::find(footer_btn_hashes_.begin(), footer_btn_hashes_.end(), focused_btn_hash_);
        if (b != footer_btn_hashes_.end()) idx = order.size() + static_cast<size_t>(b - footer_btn_hashes_.begin());
    } else {
        auto it = std::find(order.begin(), order.end(), focused_field_);
        if (it != order.end()) idx = static_cast<size_t>(it - order.begin());
    }
    const size_t next = (idx == n) ? (reverse ? n - 1 : 0)
                                   : (reverse ? (idx + n - 1) % n : (idx + 1) % n);
    if (next < order.size()) {
        focused_field_ = order[next];
        select_all_text();
        focused_btn_hash_ = 0;
        reveal_focus_ = true;
    } else {
        focused_field_ = TextFieldId::None;
        focused_btn_hash_ = footer_btn_hashes_[next - order.size()];
    }
}

bool AppWindow::route_footer_key(WPARAM vk) {
    if (focused_btn_hash_ == 0) return false;
    auto b = std::find(footer_btn_hashes_.begin(), footer_btn_hashes_.end(), focused_btn_hash_);
    if (b == footer_btn_hashes_.end()) { focused_btn_hash_ = 0; return false; }
    if (vk == VK_LEFT || vk == VK_RIGHT) {
        const size_t n = footer_btn_hashes_.size();
        const size_t i = static_cast<size_t>(b - footer_btn_hashes_.begin());
        focused_btn_hash_ = footer_btn_hashes_[vk == VK_LEFT ? (i + n - 1) % n : (i + 1) % n];
        request_redraw();
        return true;
    }
    if (vk == VK_RETURN || vk == VK_SPACE) {
        for (const auto& hb : buttons_) {
            if (hb.hash == focused_btn_hash_ && hb.enabled && hb.on_click) {
                auto click = hb.on_click; // the click may rebuild buttons_
                click();
                request_redraw();
                return true;
            }
        }
    }
    return false;
}

std::wstring AppWindow::validate_active_modal(TextFieldId* field) const {
    TextFieldId dummy = TextFieldId::None;
    TextFieldId& at = field ? *field : dummy;
    at = TextFieldId::None;
    if (modal_ == ModalKind::NewBlock) {
        at = TextFieldId::BlockTitle;
        bool title_non_blank = false;
        for (wchar_t c : in_block_title_) {
            if (c != L' ' && c != L'\t' && c != L'\r' && c != L'\n') { title_non_blank = true; break; }
        }
        if (!title_non_blank) return L"Enter a title for this block.";
        at = TextFieldId::BlockTime;
        if (composer_start_min() < 0) return L"Use 24-hour time for the start, for example 19:00.";
        at = comp_dur_custom_ ? TextFieldId::BlockDuration : TextFieldId::None;
        if (composer_duration() < 0) return L"Set a duration from 5 to 480 min.";
        at = TextFieldId::None;
        const std::string rule_problem = repeat_rule_problem(composer_rule(), comp_date_);
        if (!rule_problem.empty()) return to_wide(rule_problem);
        at = TextFieldId::Step0;
        if (typed_steps().empty()) return L"Write the first 5-minute step.";
        at = TextFieldId::None;
        if (comp_strict_ != Strictness::L1_Gentle) {
            const RulesProblem rp = rule_fields_problem(&at);
            if (!rp.message.empty()) return to_wide(rp.message);
        }
    } else if (modal_ == ModalKind::NewHabit) {
        at = TextFieldId::BlockTitle;
        if (PlatformWin::to_utf8(in_block_title_).empty()) return L"Enter a title for this habit.";
        at = TextFieldId::BlockTime;
        if (comp_habit_trigger_ == TriggerType::Clock && composer_start_min() < 0) return L"Use 24-hour time, for example 19:00.";
        at = TextFieldId::BlockTiny;
        if (first_step(PlatformWin::to_utf8(in_block_tiny_)).empty()) return L"Write the first 5-minute step.";
    } else if (modal_ == ModalKind::NewShelfItem) {
        at = TextFieldId::ShelfTitle;
        if (PlatformWin::to_utf8(in_shelf_title_).empty()) return L"Enter a title for this item.";
        at = TextFieldId::BlockDuration;
        if (composer_duration() < 0) return L"Set a duration from 5 to 480 min.";
        at = TextFieldId::Step0;
        const Shelf* on = shelf_list(comp_shelf_id_);
        if (on && on->bucket == LifeBucket::Work && typed_steps().empty()) return L"Write the first 5-minute step.";
    } else if (modal_ == ModalKind::PauseBlock) {
        at = TextFieldId::PauseNote;
        if (!session_is_gentle(sched_.session()) && first_step(PlatformWin::to_utf8(in_pause_note_)).empty()) return L"Write where to pick this up again.";
    } else if (modal_ == ModalKind::EmergencyExit && exit_tab_ == 1) {
        at = TextFieldId::ExitReason;
        if (text::trim_ascii(PlatformWin::to_utf8(in_exit_reason_)).size() < 4) return L"Add a short reason for ending the block.";
    } else if (modal_ == ModalKind::EditShelf) {
        at = TextFieldId::ShelfName;
        const std::string problem = SqliteStore::shelf_name_problem(shelf_lists_, editing_shelf_list(), PlatformWin::to_utf8(in_shelf_name_));
        if (!problem.empty()) return to_wide(problem);
    } else if (modal_ == ModalKind::CalibrateMouse) {
        at = TextFieldId::MouseCpiInput;
        try {
            const float cpi = std::stof(PlatformWin::to_utf8(in_mouse_cpi_));
            if (cpi < 100.0f || cpi > 30000.0f) return L"Mouse sensitivity must be between 100 and 30000 DPI.";
        } catch (...) {
            return L"Enter a numeric mouse sensitivity between 100 and 30000 DPI.";
        }
    } else if (modal_ == ModalKind::Terminals) {
        const terminals::Lists typed = typed_terminals();
        at = TextFieldId::TerminalApps;
        if (const std::string p = terminals::problem(typed.terminals); !p.empty()) return to_wide(p);
        at = TextFieldId::TerminalShells;
        if (const std::string p = terminals::problem(typed.shells); !p.empty()) return to_wide(p);
    } else if (modal_ == ModalKind::CountIdle) {
        const RulesProblem rp = rule_fields_problem(&at);
        if (!rp.message.empty()) return to_wide(rp.message);
    } else if (modal_ == ModalKind::EditCategoryRule) {
        at = TextFieldId::CatRuleName;
        if (text::trim_ascii(PlatformWin::to_utf8(in_cat_rule_name_)).empty()) return L"Enter a name for this rule.";
        const RulesProblem rp = rule_fields_problem(&at);
        if (!rp.message.empty()) return to_wide(rp.message);
        at = TextFieldId::CatName;
        if (PlatformWin::to_utf8(in_cat_name_).empty()) return L"Enter a category name.";
        if (comp_limited_) {
            at = TextFieldId::LimitMins;
            const std::string mins = PlatformWin::to_utf8(in_limit_mins_);
            if (mins.empty() || std::stoi(mins) > 600) return L"Enter a daily limit from 0 to 600 minutes.";
        }
    }
    at = TextFieldId::None;
    return {};
}

void AppWindow::submit_active_modal() {
    close_app_suggestions();
    TextFieldId bad = TextFieldId::None;
    const std::wstring err = validate_active_modal(&bad);
    if (!err.empty()) {
        // Save stays enabled: trying it shows the problem and moves focus to the field to fix
        modal_submit_attempted_ = true;
        if (bad != TextFieldId::None) {
            if (modal_ == ModalKind::NewBlock && is_rule_field(bad)) { comp_more_open_ = true; load_rule_activity(); }
            reveal_focus_ = true;
            focused_field_ = bad;
            focused_btn_hash_ = 0;
            caret_to_end();
        }
        request_redraw();
        return;
    }

    if (modal_ == ModalKind::NewBlock) {
        const std::string title = text::trim_ascii(PlatformWin::to_utf8(in_block_title_));
        TaskBlock t{};
        bool existed = false;
        if (!editing_id_.empty()) {
            if (auto ex = db_.get_task(editing_id_)) { t = *ex; existed = true; }
            else t.id = editing_id_;
        } else {
            t.id = SqliteStore::generate_id("t");
        }
        const TaskBlock before = t;
        t.title = title;
        t.description = text::trim_ascii(PlatformWin::to_utf8(in_block_desc_));
        t.start_time = hhmm_of(composer_start_min());
        t.duration_minutes = composer_duration();
        t.end_time = SchedulerEngine::compute_end_hhmm(t.start_time, t.duration_minutes);
        t.repeat = composer_rule();
        t.scheduled_epoch_s = 0;
        if (task_is_repeating(t)) {
            t.completed = false;
            // A block saved before first days existed stays undated unless its first day matters
            const bool needs_first_day = t.repeat.interval > 1 || t.repeat.freq == RepeatFreq::Monthly || t.repeat.end == RepeatEnd::Count;
            t.start_date = (comp_date_dated_ || comp_date_changed_ || needs_first_day) ? day_key(comp_date_) : std::string{};
            // Days changed on their own stay while their day still belongs to the rule
            t.exceptions.clear();
            TaskBlock probe = t;
            for (const auto& x : comp_exceptions_) {
                int64_t sd = 0;
                if (parse_day_key(x.series_day, sd) && series_has_day(probe, sd)) t.exceptions.push_back(x);
            }
        } else {
            t.start_date = day_key(comp_date_);
            t.exceptions.clear();
            // Rescheduling a finished one-off block makes it due again
            if (existed && (t.start_date != before.start_date || t.start_time != before.start_time)) t.completed = false;
        }
        t.bucket = static_cast<LifeBucket>(comp_bucket_);
        t.strictness = comp_strict_;
        const std::vector<std::string> steps = typed_steps();
        t.tiny_action = steps.front();
        t.steps = checklist::more_of(steps);
        t.launch_target = PlatformWin::to_utf8(in_block_launch_);
        t.allowed = rule_fields();
        t.pad = comp_pad_;
        db_.upsert_task(t);
        const std::string cluster = (!t.context_cluster.empty() && t.context_cluster != "general") ? t.context_cluster : t.title;
        if (t.description != before.description) guard_cache_.forget_context(cluster, &db_);
        if (ActiveSession& s = sched_.guarded(); sched_.is_session_task(t.id) && session_is_locked(s)) {
            show_toast(L"Saved. The running Lockdown block keeps its settings until it ends.");
        } else if (sched_.is_session_task(t.id)) {
            s.title = s.tiny_mode ? (t.title + " (5 min)") : t.title;
            s.context_cluster = cluster;
            s.description = t.description;
            sched_.refresh_steps(t);
            s.launch_target = t.launch_target;
            s.allowed = t.allowed;
            s.strictness = t.strictness;
            s.bucket = t.bucket;
            s.pad = t.pad;
        }        in_block_title_.clear(); in_block_tiny_.clear(); in_block_launch_.clear();
        comp_pad_.seed = PadSynth::random_seed();
        reload_cache();
        close_modal();
        if (page_ == NavPage::Schedule) cal_reveal_task(t.id);
    } else if (modal_ == ModalKind::NewHabit) {
        const std::string title = PlatformWin::to_utf8(in_block_title_);
        HabitTrigger h{};
        if (!editing_id_.empty()) {
            for (const auto& ex : habits_) {
                if (ex.id == editing_id_) { h = ex; break; }
            }
            if (h.id.empty()) h.id = editing_id_;
        } else {
            h.id = SqliteStore::generate_id("h");
        }
        h.title = title;
        h.tiny_action = PlatformWin::to_utf8(in_block_tiny_);
        h.launch_target = PlatformWin::to_utf8(in_block_launch_);
        h.trigger_type = comp_habit_trigger_;
        h.trigger_spec = (comp_habit_trigger_ == TriggerType::Clock)
            ? hhmm_of(composer_start_min())
            : std::string(trigger_type_label(comp_habit_trigger_));
        h.strictness = Strictness::L1_Gentle;
        h.bucket = static_cast<LifeBucket>(comp_bucket_);
        h.duration_minutes = 5;
        h.pad = comp_pad_;
        db_.upsert_habit(h);
        in_block_title_.clear(); in_block_tiny_.clear(); in_block_launch_.clear();
        comp_pad_.seed = PadSynth::random_seed();
        reload_cache();
        close_modal();
    } else if (modal_ == ModalKind::NewShelfItem) {
        const std::string title = PlatformWin::to_utf8(in_shelf_title_);
        ShelfItem s{};
        if (!editing_id_.empty()) {
            for (const auto& ex : shelves_) {
                if (ex.id == editing_id_) { s = ex; break; }
            }
            if (s.id.empty()) s.id = editing_id_;
        } else {
            s.id = SqliteStore::generate_id("s");
            s.energy_level = (comp_shelf_id_ == kWatchShelf) ? "Low" : "Med";
        }
        s.shelf = comp_shelf_id_;
        s.title = title;
        s.est_minutes = composer_duration();
        s.progress_cursor = PlatformWin::to_utf8(in_shelf_progress_);
        const std::vector<std::string> steps = typed_steps();
        s.tiny_action = steps.empty() ? std::string() : steps.front();
        s.steps = checklist::more_of(steps);
        const Shelf* on = shelf_list(comp_shelf_id_);
        s.due_day = on && on->bucket == LifeBucket::Work ? comp_due_day_ : std::string();
        s.launch_target = PlatformWin::to_utf8(in_shelf_launch_);
        db_.upsert_shelf_item(s);
        planner_.mark_due({{s.id, false, {}, {}, {}, 0, s.due_day, {}}}, now_epoch()); // whoever set the date knows
        shelf_id_ = comp_shelf_id_;
        in_shelf_title_.clear(); in_shelf_launch_.clear(); in_shelf_progress_.clear();
        reload_cache();
        close_modal();
    } else if (modal_ == ModalKind::EditShelf) {
        Shelf s{};
        if (const Shelf* old = shelf_list(editing_shelf_list())) s = *old;
        s.name = text::trim_ascii(PlatformWin::to_utf8(in_shelf_name_));
        s.bucket = static_cast<LifeBucket>(std::clamp(comp_shelf_bucket_, 0, 2));
        if (const int id = db_.upsert_shelf(s); id >= 0) shelf_id_ = id;
        reload_cache();
        close_modal();
    } else if (modal_ == ModalKind::CountIdle) {
        const categories::CountIdle list = categories::edit_count_idle(count_idle_, rule_fields(), has_limits(), now_epoch(), settings_.daily_reset_hour);
        set_count_idle(list);
        close_modal();
        if (list.due_s > 0) show_toast(L"What you took out keeps counting until " + starts_label(list.due_s));
    } else if (modal_ == ModalKind::Terminals) {
        const terminals::Config c = terminals::edit(terminals_, typed_terminals(), category_rules_, rule_windows_, now_epoch(), settings_.daily_reset_hour);
        set_terminals(c);
        close_modal();
        if (c.due_s > 0) show_toast(L"Your limits need this, so it changes " + starts_label(c.due_s));
    } else if (modal_ == ModalKind::EditCategoryRule) {
        CategoryRule r = rule_from_form();
        if (r.id.empty()) r.id = SqliteStore::generate_id("cr");
        in_cat_name_ = L"Work";
        close_modal();
        save_category_rule(r);
    } else if (modal_ == ModalKind::CalibrateMouse) {
        const float cpi = std::clamp(std::stof(PlatformWin::to_utf8(in_mouse_cpi_)), 100.0f, 30000.0f);
        settings_.mouse_cpi = cpi;
        win_tel_.set_mouse_cpi(cpi);
        persist_settings();
        close_modal();
    } else if (modal_ == ModalKind::ProgressGoals) {
        settings_.consistency_window_days = std::clamp(comp_goal_window_, 7, 30);
        settings_.consistency_target_pct = std::clamp(comp_goal_target_pct_, 0, 100);
        settings_.daily_baseline_minutes = std::clamp(comp_goal_baseline_min_, 5, 120);
        persist_settings();
        refresh_progress_summary();
        close_modal();
    } else if (modal_ == ModalKind::PauseBlock) {
        sched_.note_next_step(first_step(PlatformWin::to_utf8(in_pause_note_)));
        close_modal();
        pause_for(pause_minutes_);
        reload_cache();
    } else if (modal_ == ModalKind::EmergencyExit && exit_tab_ == 1) {
        submit_emergency_exit();
    } else if (modal_ == ModalKind::GuardAppeal) {
        submit_guard_appeal();
    } else if (modal_ == ModalKind::ConfirmClearData) {
        audio_muter_.unmute_all();
        activity_tracker_.finalize_current(now_epoch());
        guard_engine_.finalize_open_span(now_epoch());
        db_.clear_all_user_data();
        db_.add_default_category_rules();
        in_category_search_.clear();
        guard_cache_.clear();
        sched_.stop_all(now_epoch(), /*log_partial=*/false);
        pending_reminders_.clear();
        after_this_.clear();
        missed_.clear();
        telemetry_ = SqliteStore::PersistedTelemetry{};
        telemetry_.day_bucket = sched_.day_bucket(now_epoch());
        telemetry_dirty_ = false;
        move_heat_dirty_ = true;
        click_heat_dirty_ = true;
        settings_.off_duty = false;
        undo_restore_ = nullptr;
        in_activity_filter_.clear();
        persist_settings();
        reload_cache();
        close_modal();
        show_toast(L"All local data cleared");
    }
}

void AppWindow::submit_emergency_exit() {
    const std::string reason = text::trim_ascii(PlatformWin::to_utf8(in_exit_reason_));
    const std::vector<EmergencyExitRecord> prior = exits_;
    const bool is_repeat = !prior.empty();
    const std::string task_title = sched_.guarded().active ? sched_.guarded().title : "General";
    const int64_t row_id = db_.add_emergency_exit_returning_id({now_timestamp_short(), task_title, reason, is_repeat});
    sched_.stop_all(now_epoch(), /*log_partial=*/true);
    reload_cache();
    const std::function<void()> next = std::move(after_exit_);
    close_modal();
    if (is_repeat) {
        refresh_gemini_key_status();
        dispatch_async_helium_exit_reflection(row_id, task_title, reason, prior);
    }
    if (next) next();
}

void AppWindow::delete_with_undo(const std::wstring& toast, std::function<void()> do_delete,
                                 std::function<void()> restore) {
    undo_restore_ = std::move(restore);
    do_delete();
    show_toast(toast, /*with_undo=*/true);
}

void AppWindow::perform_undo() {
    if (!undo_restore_) return;
    const std::function<void()> restore = std::move(undo_restore_);
    undo_restore_ = nullptr;
    toast_until_ms_ = 0; toast_msg_.clear(); toast_has_undo_ = false;
    restore();
}

std::string AppWindow::build_real_coach_digest() const {
    char buf[128]{};
    std::ostringstream oss;
    oss << "# Lucent AI Coach Digest\n"
        << "> Review my adherence, app & website activity, quota usage, emergency exits, and focus patterns. Suggest schedule tweaks or flag overwork.\n\n"
        << "## Live Telemetry (Real)\n";
    std::snprintf(buf, sizeof(buf), "- Mouse travel: %.1f m today / %.1f m total\n",
                  telemetry_.mouse_meters_today, telemetry_.mouse_meters_total);
    oss << buf;
    oss << "- Keystrokes: " << telemetry_.keystrokes_today << " today / " << telemetry_.keystrokes_total
        << " total (aggregate counts only)\n"
        << "- Clicks: " << telemetry_.clicks_today << " today / " << telemetry_.clicks_total << " total\n"
        << "- Active focus today: " << (telemetry_.focus_seconds_today / 60) << " min | Blocks shipped: "
        << telemetry_.shipped_blocks_total << "\n\n";

    const char* range_lbl = (stats_range_ == 0) ? "Today" : (stats_range_ == 1 ? "7 Days" : (stats_range_ == 2 ? "30 Days" : "All"));
    oss << "## Productivity & Progress (" << range_lbl << ")\n"
        << "- Consistency: " << progress_summary_.qualified_days << " of "
        << progress_summary_.consistency_window_days << " days (" << progress_summary_.consistency_pct << "%";
    if (progress_summary_.consistency_target_pct > 0) {
        oss << ", target " << progress_summary_.consistency_target_pct << "%";
        if (progress_summary_.goal_met) oss << ", goal met";
    }
    oss << ")\n"
        << "- Focus time (" << range_lbl << "): " << (progress_summary_.focus_seconds / 60) << " min | Completed blocks: "
        << progress_summary_.completed_blocks;
    if (progress_summary_.partial_sessions > 0) {
        oss << " | Partial sessions: " << progress_summary_.partial_sessions;
    }
    if (progress_summary_.tiny_starts > 0) {
        oss << " | 5-min starts: " << progress_summary_.tiny_starts;
        if (progress_summary_.tiny_breakthroughs > 0) {
            oss << " (" << progress_summary_.tiny_breakthroughs << " breakthroughs, "
                << (progress_summary_.tiny_breakthrough_seconds / 60) << " min)";
        }
    }
    oss << "\n";
    if (progress_summary_.intentional_pct >= 0) {
        oss << "- Intentional time (Work + Hobby + Fun vs Drift): " << progress_summary_.intentional_pct << "%\n";
    }
    if (progress_summary_.quota_tracked_days > 0) {
        oss << "- Days within limits: " << progress_summary_.quota_within_days << " of "
            << progress_summary_.quota_tracked_days << " days\n";
    }
    if (!progress_summary_.best_focus_window.empty()) {
        oss << "- Peak focus window: " << progress_summary_.best_focus_window
            << " (" << progress_summary_.best_focus_window_pct << "% of focus/work/hobby)\n";
    }
    if (progress_summary_.habits_done > 0 || progress_summary_.shelf_advances > 0 || progress_summary_.off_duty_evenings > 0) {
        oss << "- Milestones: " << progress_summary_.habits_done << " habits";
        if (!progress_summary_.top_habit_anchor.empty()) {
            oss << " (top anchor: " << progress_summary_.top_habit_anchor << ")";
        }
        oss << ", " << progress_summary_.shelf_advances << " shelf advances, "
            << progress_summary_.off_duty_evenings << " Off-Duty evenings\n";
    }
    oss << "\n## Activity Breakdown\n"
        << "- Active time: " << (activity_summary_.active_seconds / 60) << " min | Work: "
        << (activity_summary_.work_seconds / 60) << " min | Hobby: " << (activity_summary_.hobby_seconds / 60)
        << " min | Fun: " << (activity_summary_.fun_seconds / 60) << " min | Mindless Drift: "
        << (activity_summary_.drift_seconds / 60) << " min | AFK: " << (activity_summary_.afk_seconds / 60) << " min\n";
    if (!activity_summary_.top_apps.empty()) {
        oss << "- Top Apps: ";
        for (size_t i = 0; i < std::min<size_t>(5, activity_summary_.top_apps.size()); ++i) {
            if (i) oss << ", ";
            oss << activity_summary_.top_apps[i].label << " (" << (activity_summary_.top_apps[i].seconds / 60) << "m)";
        }
        oss << "\n";
    }
    if (!activity_summary_.top_domains.empty()) {
        oss << "- Top Websites: ";
        for (size_t i = 0; i < std::min<size_t>(5, activity_summary_.top_domains.size()); ++i) {
            if (i) oss << ", ";
            oss << activity_summary_.top_domains[i].label << " (" << (activity_summary_.top_domains[i].seconds / 60) << "m)";
        }
        oss << "\n";
    }

    if (!block_records_.empty()) {
        oss << "\n## Blocked Apps & Websites (" << range_lbl << ")\n";
        for (size_t i = 0; i < std::min<size_t>(10, block_records_.size()); ++i) {
            oss << "- " << block_records_[i].target << ": " << block_records_[i].reason << "\n";
        }
    }

    oss << "\n## Scheduled Blocks (" << tasks_.size() << ")\n";
    oss << sched_.blocks_digest(now_epoch());
    oss << "\n## Emergency Exits (" << exits_.size() << ")\n";
    if (exits_.empty()) oss << "- None recorded.\n";
    else {
        for (const auto& ex : exits_) {
            oss << "- " << ex.timestamp << " " << ex.task_title << ": \"" << ex.justification << "\"\n";
            if (!ex.reflection.empty()) {
                oss << "  - Reflection: " << ex.reflection << "\n";
            }
        }
    }
    return oss.str();
}

void AppWindow::play_pad_preview(const PadConfig& cfg) {
    motif_playing_cfg_ = PadSynth::sanitized(cfg);
    motif_play_start_ms_ = GetTickCount64();
    motif_anim_step_ = 0;
    audio_.play_async(motif_playing_cfg_);
    animating_ = true;
    request_redraw();
}

void AppWindow::show_toast(const std::wstring& msg, bool with_undo) {
    toast_msg_ = msg;
    toast_has_undo_ = with_undo;
    toast_finish_ = false;
    toast_until_ms_ = GetTickCount64() + (with_undo ? 5500ULL : 2600ULL);
    request_redraw();
}

D2D1_RECT_F AppWindow::clip_hit_rect(D2D1_RECT_F r) const noexcept {
    if (!clipping_hits_ && !modal_clipping_hits_) return r;
    const D2D1_RECT_F& clip = modal_clipping_hits_ ? modal_body_clip_ : content_clip_;
    D2D1_RECT_F out{
        std::max(r.left, clip.left),
        std::max(r.top, clip.top),
        std::min(r.right, clip.right),
        std::min(r.bottom, clip.bottom)
    };
    if (out.right <= out.left || out.bottom <= out.top) {
        return D2D1::RectF(-10000.0f, -10000.0f, -10000.0f, -10000.0f);
    }
    return out;
}

void AppWindow::on_mouse_wheel(int delta) {
    if (modal_ != ModalKind::None) {
        if (app_suggestions_wheel(delta)) return;
        modal_scroll_target_ -= static_cast<float>(delta) * 0.45f;
        const float max_ms = std::max(0.0f, modal_content_h_ - modal_viewport_h_);
        modal_scroll_target_ = std::clamp(modal_scroll_target_, 0.0f, max_ms);
        animating_ = animations_enabled();
        request_redraw();
        return;
    }
    if (cal_wheel(delta)) return;
    scroll_target_ -= static_cast<float>(delta) * 0.45f;
    const float max_s = std::max(0.0f, content_height_ - viewport_height_);
    scroll_target_ = std::clamp(scroll_target_, 0.0f, max_s);
    animating_ = animations_enabled();
    request_redraw();
}

void AppWindow::on_key_down(WPARAM vk) {
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

    if (ctrl && vk == 'Q') {
        request_quit();
        return;
    }
    if (ctrl && vk == 'W') {
        if (settings_.close_to_tray) hide_to_tray();
        else request_quit();
        return;
    }
    if (ctrl && vk == 'Z' && focused_field_ == TextFieldId::None && toast_has_undo_) {
        perform_undo();
        return;
    }

    if (plan_open_ && plan_key(vk, shift)) return;
    if (app_suggestions_key(vk)) return; // the innermost layer first
    if (vk == VK_ESCAPE && mm_.open) {
        mm_.open = false; // the innermost layer first
        request_redraw();
        return;
    }
    if (modal_ == ModalKind::None && page_ == NavPage::Schedule && cal_key(vk, ctrl, shift)) return;

    if (vk == VK_ESCAPE) {
        if (strict_help_pinned_) { strict_help_pinned_ = false; request_redraw(); return; }
        if (modal_ != ModalKind::None) { close_modal(); return; }
        if (focused_field_ != TextFieldId::None) { focused_field_ = TextFieldId::None; request_redraw(); return; }
    }
    if (modal_ != ModalKind::None && focused_field_ == TextFieldId::None && route_footer_key(vk)) return;

    if (focused_field_ != TextFieldId::None) {
        if ((vk == VK_UP || vk == VK_DOWN) && focused_field_ == TextFieldId::BlockTime) {
            // Up and Down step the start by 15 min, with Shift by an hour
            int m = minute_of_day(text::trim_ascii(PlatformWin::to_utf8(in_block_time_)));
            if (m < 0) m = 19 * 60;
            const int step = shift ? 60 : 15;
            m = (vk == VK_UP) ? (m / step + 1) * step : ((m + step - 1) / step - 1) * step;
            in_block_time_ = to_wide(hhmm_of(m));
            caret_to_end();
            request_redraw();
            return;
        }
        if (steps_key(vk, ctrl, shift)) return;
        if (vk == VK_RETURN && focused_field_ == TextFieldId::BlockDescription && !ctrl) { // Ctrl+Enter saves
            text_edit::insert(edit_state(), in_block_desc_, L"\n", field_max_length(), /*lines=*/true);
            caret_ms_ = GetTickCount64();
            reveal_focus_ = true;
            request_redraw();
            return;
        }
        if (focused_field_ == TextFieldId::HeroStep && ((ctrl && vk == 'V') || (shift && vk == VK_INSERT))) {
            const std::string clip = PlatformWin::to_utf8(PlatformWin::paste_from_clipboard(hwnd_));
            if (checklist::split_list(clip).size() > 1) { add_hero_steps(clip); return; }
        }
        if (field_edit_key(vk, ctrl, shift)) return;
        if (vk == VK_TAB) {
            const bool adding = modal_ == ModalKind::None && (focused_field_ == TextFieldId::Capture || focused_field_ == TextFieldId::CaptureStep);
            if (focused_field_ == TextFieldId::HeroStep) { focused_field_ = TextFieldId::None; request_redraw(); return; }
            const bool quick = focused_field_ == TextFieldId::QuickTitle || focused_field_ == TextFieldId::QuickStep;
            if (focused_field_ == TextFieldId::HoursFrom || focused_field_ == TextFieldId::HoursTo) {
                focused_field_ = focused_field_ == TextFieldId::HoursFrom ? TextFieldId::HoursTo : TextFieldId::HoursFrom;
                select_all_text();
            } else if (quick) focused_field_ = focused_field_ == TextFieldId::QuickTitle ? TextFieldId::QuickStep : TextFieldId::QuickTitle;
            else if (adding) focused_field_ = focused_field_ == TextFieldId::Capture && !in_capture_.empty() ? TextFieldId::CaptureStep : TextFieldId::Capture;
            else cycle_modal_field(shift);
            request_redraw();
            return;
        }
        if (vk == VK_RETURN) {
            if (focused_field_ == TextFieldId::ActivityFilter) {
                refresh_activity_summary();
                focused_field_ = TextFieldId::None;
            } else if (focused_field_ == TextFieldId::CategorySearch) {
                focused_field_ = TextFieldId::None;
            } else if (modal_ == ModalKind::None && (focused_field_ == TextFieldId::Capture || focused_field_ == TextFieldId::CaptureStep)) {
                capture_enter();
            } else if (focused_field_ == TextFieldId::HeroStep) {
                if (text::trim_ascii(PlatformWin::to_utf8(in_hero_step_)).empty()) focused_field_ = TextFieldId::None;
                else add_hero_steps(PlatformWin::to_utf8(in_hero_step_));
            } else if (modal_ != ModalKind::None) {
                submit_active_modal();
            } else {
                focused_field_ = TextFieldId::None;
            }
            request_redraw();
            return;
        }
        return;
    }

    if (modal_ == ModalKind::CalibrateMouse && focused_field_ == TextFieldId::None && vk == VK_SPACE) {
        if (!win_tel_.is_calibrating()) {
            cal_measured_cpi_ = 0.0;
            win_tel_.start_calibration();
            animating_ = true;
        } else {
            const double counts = win_tel_.calibration_straight_counts();
            win_tel_.stop_calibration();
            const double ref_inches[3] = {10.0 / 2.54, 8.56 / 2.54, 1.0};
            if (counts >= 40.0) {
                cal_measured_cpi_ = std::clamp(counts / ref_inches[cal_ref_idx_ % 3], 100.0, 30000.0);
                in_mouse_cpi_ = std::to_wstring(static_cast<int>(std::round(cal_measured_cpi_)));
            }
        }
        request_redraw();
        return;
    }

    if (modal_ != ModalKind::None) {
        if (vk == VK_TAB) { cycle_modal_field(shift); request_redraw(); }
        else if (vk == VK_RETURN) { submit_active_modal(); }
        else {
            const float max_ms = std::max(0.0f, modal_content_h_ - modal_viewport_h_);
            if (vk == VK_NEXT) { modal_scroll_target_ = std::clamp(modal_scroll_target_ + modal_viewport_h_ * 0.8f, 0.0f, max_ms); animating_ = animations_enabled(); request_redraw(); }
            else if (vk == VK_PRIOR) { modal_scroll_target_ = std::clamp(modal_scroll_target_ - modal_viewport_h_ * 0.8f, 0.0f, max_ms); animating_ = animations_enabled(); request_redraw(); }
        }
        return;
    }

    // Standard KDE HIG accelerators (modifier + alphanumeric, plus direct navigation when idle)
    if (ctrl && vk == 'F' && page_ == NavPage::Stats && stats_mode_ == 2) {
        focused_field_ = TextFieldId::CategorySearch;
        select_all_text();
        request_redraw();
        return;
    }
    if (ctrl && vk == 'F' && page_ == NavPage::Stats) {
        stats_mode_ = 1;
        refresh_activity_summary();
        focused_field_ = TextFieldId::ActivityFilter;
        select_all_text();
        request_redraw();
        return;
    }
    if (ctrl && vk == VK_TAB) {
        if (page_ == NavPage::Shelves) {
            const size_t n = shelf_lists_.size();
            for (size_t i = 0; i < n; ++i) {
                if (shelf_lists_[i].id != shelf_id_) continue;
                shelf_id_ = shelf_lists_[(i + (shift ? n - 1 : 1)) % n].id;
                break;
            }
            request_redraw();
            return;
        }
        if (page_ == NavPage::Stats) {
            stats_mode_ = (stats_mode_ + (shift ? 3 : 1)) % 4;
            if (stats_mode_ == 0) refresh_progress_summary();
            else if (stats_mode_ == 1) refresh_activity_summary();
            else if (stats_mode_ == 2) refresh_category_usage();
            request_redraw();
            return;
        }
    }
    if (ctrl && vk == 'N') {
        if (page_ == NavPage::Shelves) open_modal(shelf_lists_.empty() ? ModalKind::EditShelf : ModalKind::NewShelfItem);
        else if (page_ == NavPage::Stats && stats_mode_ == 2) open_modal(ModalKind::EditCategoryRule);
        else open_modal(ModalKind::NewBlock);
        return;
    }
    if (ctrl && vk == VK_OEM_COMMA) {
        switch_page(NavPage::Settings);
        return;
    }
    if (vk >= '1' && vk <= '5') {
        switch_page(static_cast<NavPage>(vk - '1'));
        return;
    }
    if (vk == VK_SPACE && page_ == NavPage::Today && sched_.session().active) {
        toggle_pause();
        return;
    }
    // Keyboard scrolling for accessibility
    const float max_s = std::max(0.0f, content_height_ - viewport_height_);
    if (vk == VK_NEXT) { scroll_target_ = std::clamp(scroll_target_ + viewport_height_ * 0.8f, 0.0f, max_s); animating_ = animations_enabled(); request_redraw(); }
    else if (vk == VK_PRIOR) { scroll_target_ = std::clamp(scroll_target_ - viewport_height_ * 0.8f, 0.0f, max_s); animating_ = animations_enabled(); request_redraw(); }
    else if (vk == VK_DOWN) { scroll_target_ = std::clamp(scroll_target_ + 48.0f, 0.0f, max_s); animating_ = animations_enabled(); request_redraw(); }
    else if (vk == VK_UP) { scroll_target_ = std::clamp(scroll_target_ - 48.0f, 0.0f, max_s); animating_ = animations_enabled(); request_redraw(); }
    else if (vk == VK_HOME) { scroll_target_ = 0.0f; animating_ = animations_enabled(); request_redraw(); }
    else if (vk == VK_END) { scroll_target_ = max_s; animating_ = animations_enabled(); request_redraw(); }
}

void AppWindow::on_char(wchar_t ch) {
    if (focused_field_ == TextFieldId::None || ch < 32 || ch == 127) return;
    if (field_max_length() <= 3 && (ch < L'0' || ch > L'9')) return; // counts take digits only
    auto* buf = active_field_buffer();
    if (!buf) return;
    text_edit::insert(edit_state(), *buf, std::wstring_view(&ch, 1), field_max_length());
    caret_ms_ = GetTickCount64();
    reveal_focus_ = true;
    field_text_changed();
    request_redraw();
}

// ----------------------------------------------------------------------------
// The focused field's cursor and selection (text_edit.hpp has the rules)
// ----------------------------------------------------------------------------

text_edit::State& AppWindow::edit_state() {
    if (edit_field_ != focused_field_) caret_to_end();
    if (const auto* buf = active_field_buffer()) text_edit::clamp(edit_, *buf);
    return edit_;
}

void AppWindow::caret_to_end() {
    edit_field_ = focused_field_;
    edit_ = text_edit::State{};
    edit_scroll_x_ = 0.0f;
    caret_ms_ = GetTickCount64();
}

void AppWindow::select_all_text() {
    caret_to_end();
    edit_.anchor = 0;
}

size_t AppWindow::field_max_length() const {
    if (focused_field_ == TextFieldId::RepeatEvery) return 2;
    if (focused_field_ == TextFieldId::RepeatCount || focused_field_ == TextFieldId::BlockDuration || focused_field_ == TextFieldId::LimitMins ||
        focused_field_ == TextFieldId::PlanMinutes) return 3;
    if (is_step_field(focused_field_) || focused_field_ == TextFieldId::HeroStep) return checklist::kMaxStepChars;
    return is_rule_field(focused_field_) || focused_field_ == TextFieldId::BlockDescription ? kMaxLongText : kMaxText;
}

size_t AppWindow::field_position(TextFieldId id, float x, float y) const {
    const auto it = field_layouts_.find(static_cast<int>(id));
    if (it == field_layouts_.end() || !it->second.layout) return text_edit::kEnd;
    const FieldLayout& fl = it->second;
    BOOL trailing = FALSE, inside = FALSE;
    DWRITE_HIT_TEST_METRICS m{};
    if (FAILED(fl.layout->HitTestPoint(x - fl.x, y - fl.y, &trailing, &inside, &m))) return text_edit::kEnd;
    if (!trailing) return m.textPosition;
    // The position after a wrapped line's last character is drawn at the start of the next line: stay on this one
    const size_t after = m.textPosition + m.length;
    float cx = 0.0f, cy = 0.0f;
    DWRITE_HIT_TEST_METRICS at{};
    fl.layout->HitTestTextPosition(static_cast<UINT32>(after), FALSE, &cx, &cy, &at);
    return cy > m.top + 1.0f ? m.textPosition : after;
}

bool AppWindow::over_text_field(float x, float y) const {
    if (suggest_.open && pt_in_rect(x, y, suggest_.rect)) return false;
    return std::any_of(fields_.begin(), fields_.end(), [&](const HitField& f) { return pt_in_rect(x, y, f.rect); });
}

// Keys that move the cursor, select or edit. False leaves the key to its usual meaning.
bool AppWindow::field_edit_key(WPARAM vk, bool ctrl, bool shift) {
    auto* buf = active_field_buffer();
    if (!buf) return false;
    text_edit::State& st = edit_state();
    bool changed = false;
    if (ctrl && vk == 'A') {
        select_all_text();
    } else if (ctrl && (vk == 'C' || vk == 'X' || vk == VK_INSERT)) {
        if (!text_edit::has_selection(st)) return true;
        PlatformWin::copy_to_clipboard(hwnd_, PlatformWin::to_utf8(text_edit::selected(st, *buf)));
        if (vk == 'X') changed = text_edit::erase_selection(st, *buf);
    } else if ((ctrl && vk == 'V') || (shift && vk == VK_INSERT)) {
        std::wstring clip = PlatformWin::paste_from_clipboard(hwnd_);
        if (field_max_length() <= 3) std::erase_if(clip, [](wchar_t c) { return c < L'0' || c > L'9'; });
        text_edit::insert(st, *buf, clip, field_max_length(), /*lines=*/focused_field_ == TextFieldId::BlockDescription);
        changed = true;
    } else if (vk == VK_BACK || vk == VK_DELETE) {
        changed = text_edit::erase(st, *buf, vk == VK_DELETE, ctrl);
    } else if (vk == VK_LEFT || vk == VK_RIGHT) {
        text_edit::step(st, *buf, vk == VK_RIGHT, ctrl, shift);
    } else if (vk == VK_HOME || vk == VK_END) {
        size_t to = vk == VK_HOME ? 0 : buf->size();
        const auto it = field_layouts_.find(static_cast<int>(focused_field_));
        if (!ctrl && field_wraps(focused_field_) && it != field_layouts_.end() && it->second.layout) {
            // Of the wrapped line the cursor is on
            float cx = 0.0f, cy = 0.0f;
            DWRITE_HIT_TEST_METRICS m{};
            it->second.layout->HitTestTextPosition(static_cast<UINT32>(st.caret), FALSE, &cx, &cy, &m);
            to = field_position(focused_field_, it->second.x + (vk == VK_HOME ? 0.0f : 100000.0f), it->second.y + cy + m.height * 0.5f);
        }
        text_edit::move_to(st, *buf, to, shift);
    } else if ((vk == VK_UP || vk == VK_DOWN) && field_wraps(focused_field_)) {
        const auto it = field_layouts_.find(static_cast<int>(focused_field_));
        if (it == field_layouts_.end() || !it->second.layout) return true;
        float cx = 0.0f, cy = 0.0f;
        DWRITE_HIT_TEST_METRICS m{};
        it->second.layout->HitTestTextPosition(static_cast<UINT32>(st.caret), FALSE, &cx, &cy, &m);
        const float y = cy + m.height * (vk == VK_UP ? -0.5f : 1.5f);
        const size_t to = y < 0.0f ? 0 : y > it->second.h ? buf->size() : field_position(focused_field_, it->second.x + cx, it->second.y + y);
        text_edit::move_to(st, *buf, to, shift);
    } else {
        return false;
    }
    caret_ms_ = GetTickCount64();
    reveal_focus_ = true;
    if (changed) field_text_changed();
    request_redraw();
    return true;
}

bool AppWindow::caret_on_edge_line(bool top) {
    const auto it = field_layouts_.find(static_cast<int>(focused_field_));
    if (it == field_layouts_.end() || !it->second.layout) return true;
    float cx = 0.0f, cy = 0.0f;
    DWRITE_HIT_TEST_METRICS m{};
    it->second.layout->HitTestTextPosition(static_cast<UINT32>(edit_state().caret), FALSE, &cx, &cy, &m);
    return top ? cy < m.height * 0.5f : cy + m.height * 1.5f > it->second.h;
}

void AppWindow::update_slider_from_x(SliderId id, float x, const HitSlider& hs) {
    const float w = std::max(1.0f, hs.rect.right - hs.rect.left);
    const float t = std::clamp((x - hs.rect.left) / w, 0.0f, 1.0f);
    const float v = hs.min_val + t * (hs.max_val - hs.min_val);

    PadConfig& cfg = (modal_ == ModalKind::NewBlock || modal_ == ModalKind::NewHabit) ? comp_pad_ : settings_.default_pad;
    switch (id) {
    case SliderId::PitchMin: cfg.min_hz = std::round(std::min(v, cfg.max_hz - 60.0f) / 10.0f) * 10.0f; break;
    case SliderId::PitchMax: cfg.max_hz = std::round(std::max(v, cfg.min_hz + 60.0f) / 10.0f) * 10.0f; break;
    case SliderId::Speed:    cfg.step_sec = std::round(v * 50.0f) / 50.0f; break;
    case SliderId::Notes:    cfg.note_count = static_cast<int>(std::round(v)); break;
    case SliderId::Attack:   cfg.attack_sec = std::round(v * 100.0f) / 100.0f; break;
    case SliderId::Tail:     cfg.release_sec = std::round(v * 10.0f) / 10.0f; break;
    case SliderId::Warmth:   cfg.warmth_hz = std::round(v / 50.0f) * 50.0f; break;
    default: break;
    }
    cfg = PadSynth::sanitized(cfg);
    if (&cfg == &settings_.default_pad && sched_.session().active) sched_.session().pad = cfg;
    request_redraw();
}

void AppWindow::on_mouse_move(float x, float y) {
    mouse_x_ = x;
    mouse_y_ = y;
    if (dragging_modal_scrollbar_) {
        const float max_s = std::max(0.0f, modal_content_h_ - modal_viewport_h_);
        const float track_h = std::max(1.0f, modal_scrollbar_track_.bottom - modal_scrollbar_track_.top);
        const float thumb_h = std::max(24.0f, track_h * (modal_viewport_h_ / std::max(1.0f, modal_content_h_)));
        const float ratio = std::clamp((y - modal_scrollbar_track_.top - scrollbar_drag_offset_) / std::max(1.0f, track_h - thumb_h), 0.0f, 1.0f);
        modal_scroll_target_ = ratio * max_s;
        modal_scroll_y_ = modal_scroll_target_;
        request_redraw();
        return;
    }
    if (dragging_scrollbar_) {
        const float max_s = std::max(0.0f, content_height_ - viewport_height_);
        const float track_h = std::max(1.0f, scrollbar_track_.bottom - scrollbar_track_.top);
        const float thumb_h = std::max(28.0f, track_h * (viewport_height_ / std::max(1.0f, content_height_)));
        const float ratio = std::clamp((y - scrollbar_track_.top - scrollbar_drag_offset_) / std::max(1.0f, track_h - thumb_h), 0.0f, 1.0f);
        scroll_target_ = ratio * max_s;
        scroll_y_ = scroll_target_;
        request_redraw();
        return;
    }
    if (dragging_cal_scrollbar_) {
        const float max_s = std::max(0.0f, cal_content_h_ - cal_viewport_h_);
        const float track_h = std::max(1.0f, cal_scroll_track_.bottom - cal_scroll_track_.top);
        const float thumb_h = std::max(24.0f, track_h * (cal_viewport_h_ / std::max(1.0f, cal_content_h_)));
        const float ratio = std::clamp((y - cal_scroll_track_.top - scrollbar_drag_offset_) / std::max(1.0f, track_h - thumb_h), 0.0f, 1.0f);
        cal_scroll_target_ = ratio * max_s;
        cal_scroll_y_ = cal_scroll_target_;
        request_redraw();
        return;
    }
    if (dragging_slider_ != SliderId::None) {
        update_slider_from_x(dragging_slider_, x, dragging_slider_meta_);
        return;
    }
    if (dragging_text_) {
        if (const auto* buf = active_field_buffer()) {
            text_edit::move_to(edit_state(), *buf, field_position(focused_field_, x, y), /*extend=*/true);
            caret_ms_ = GetTickCount64();
            reveal_focus_ = true;
            request_redraw();
        }
        return;
    }
    if (cal_drag_.mode != CalDragMode::None && !cal_drag_.pending) {
        cal_mouse_drag(x, y);
        return;
    }
    bool hover_changed = false;
    if (page_ == NavPage::Schedule && modal_ == ModalKind::None) {
        // Calendar blocks: hover fill, and a resize cursor on their lower edge
        int hov = -1;
        bool ns = false;
        const bool over_panel = cal_panel_overlay_ && pt_in_rect(x, y, cal_panel_rect_);
        const bool over_popover = (cal_qa_.open && pt_in_rect(x, y, cal_qa_rect_)) || (cal_scope_.open && pt_in_rect(x, y, cal_scope_rect_)) ||
                                  (mm_.open && pt_in_rect(x, y, mm_.rect));
        if (!over_panel && !over_popover && pt_in_rect(x, y, cal_body_clip_)) {
            for (int i = static_cast<int>(cal_event_hits_.size()) - 1; i >= 0; --i) {
                const auto& hit = cal_event_hits_[static_cast<size_t>(i)];
                if (!pt_in_rect(x, y, hit.rect)) continue;
                hov = i;
                ns = y >= hit.full.bottom - 7.0f;
                break;
            }
        }
        if (hov != cal_hover_hit_) { cal_hover_hit_ = hov; hover_changed = true; }
        if (ns != cal_cursor_ns_) {
            cal_cursor_ns_ = ns;
            SetCursor(LoadCursorW(nullptr, ns ? IDC_SIZENS : IDC_ARROW));
        }
    } else if (cal_cursor_ns_) {
        cal_cursor_ns_ = false;
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
    }
    for (const auto& b : buttons_) {
        const bool hov = b.enabled && pt_in_rect(x, y, b.rect);
        auto it = hover_anim_.find(b.hash);
        const float cur = (it != hover_anim_.end()) ? it->second : 0.0f;
        if ((hov && cur < 0.99f) || (!hov && cur > 0.01f)) {
            hover_changed = true;
            break;
        }
    }
    if (modal_ == ModalKind::NewBlock) {
        const bool nh = pt_in_rect(x, y, strict_help_rect_);
        if (nh != strict_help_hovered_) { strict_help_hovered_ = nh; hover_changed = true; }
    } else if (strict_help_hovered_) {
        strict_help_hovered_ = false;
        hover_changed = true;
    }
    if (page_ == NavPage::Stats && stats_mode_ == 3 && stats_tab_ == 0 && modal_ == ModalKind::None) {
        int nh = -1;
        for (size_t i = 0; i < key_rects_.size(); ++i) {
            if (pt_in_rect(x, y, key_rects_[i])) { nh = i == keyboard::kKeys.size() ? keyboard::kShift : static_cast<int>(i); break; }
        }
        if (nh != hovered_key_idx_) { hovered_key_idx_ = nh; hover_changed = true; }
    } else if (hovered_key_idx_ != -1) {
        hovered_key_idx_ = -1;
        hover_changed = true;
    }
    if (page_ == NavPage::Stats && stats_mode_ == 1 && modal_ == ModalKind::None) {
        int nt = -1;
        for (size_t i = 0; i < timeline_hits_.size(); ++i) {
            if (pt_in_rect(x, y, timeline_hits_[i].rect)) { nt = static_cast<int>(i); break; }
        }
        if (nt != hovered_timeline_idx_) { hovered_timeline_idx_ = nt; hover_changed = true; }
    } else if (hovered_timeline_idx_ != -1) {
        hovered_timeline_idx_ = -1;
        hover_changed = true;
    }
    if (page_ == NavPage::Stats && stats_mode_ == 0 && modal_ == ModalKind::None) {
        int np = -1;
        for (size_t i = 0; i < progress_bar_rects_.size(); ++i) {
            if (pt_in_rect(x, y, progress_bar_rects_[i])) { np = static_cast<int>(i); break; }
        }
        if (np != hovered_progress_bar_) { hovered_progress_bar_ = np; hover_changed = true; }
        int nc = -1;
        for (size_t i = 0; i < consistency_tile_rects_.size(); ++i) {
            if (pt_in_rect(x, y, consistency_tile_rects_[i])) { nc = static_cast<int>(i); break; }
        }
        if (nc != hovered_consistency_tile_) { hovered_consistency_tile_ = nc; hover_changed = true; }
    } else {
        if (hovered_progress_bar_ != -1) { hovered_progress_bar_ = -1; hover_changed = true; }
        if (hovered_consistency_tile_ != -1) { hovered_consistency_tile_ = -1; hover_changed = true; }
    }
    if (hover_changed) {
        animating_ = animations_enabled();
        request_redraw();
    }
}

void AppWindow::on_mouse_leave() {
    mouse_x_ = -1.0f;
    mouse_y_ = -1.0f;
    hovered_key_idx_ = -1;
    hovered_timeline_idx_ = -1;
    hovered_progress_bar_ = -1;
    hovered_consistency_tile_ = -1;
    strict_help_hovered_ = false;
    animating_ = animations_enabled();
    request_redraw();
}

void AppWindow::on_mouse_down(float x, float y) {
    mouse_x_ = x;
    mouse_y_ = y;
    pressed_btn_hash_ = 0;
    focused_btn_hash_ = 0; // the focus ring is for keyboard use only

    if (app_suggestions_press(x, y)) return;
    // A press outside a popover closes it first; on the calendar it may start a drag
    if (popovers_take_press(x, y)) return;
    if (strict_help_pinned_ && modal_ != ModalKind::None) {
        // The pinned Strictness help takes this press: outside it closes it, and nothing beneath reacts
        if (!pt_in_rect(x, y, strict_help_pop_rect_)) strict_help_pinned_ = false;
        request_redraw();
        return;
    }
    if (cal_mouse_down(x, y)) return;

    // Modal scrollbar thumb drag
    if (modal_ != ModalKind::None && modal_content_h_ > modal_viewport_h_ + 2.0f) {
        D2D1_RECT_F sb_hit{modal_scrollbar_track_.left - 6.0f, modal_scrollbar_track_.top, modal_scrollbar_track_.right + 6.0f, modal_scrollbar_track_.bottom};
        if (pt_in_rect(x, y, sb_hit)) {
            const float track_h = std::max(1.0f, modal_scrollbar_track_.bottom - modal_scrollbar_track_.top);
            const float thumb_h = std::max(24.0f, track_h * (modal_viewport_h_ / modal_content_h_));
            const float ratio = modal_scroll_y_ / std::max(1.0f, modal_content_h_ - modal_viewport_h_);
            const float ty = modal_scrollbar_track_.top + ratio * (track_h - thumb_h);
            dragging_modal_scrollbar_ = true;
            scrollbar_drag_offset_ = (y >= ty && y <= ty + thumb_h) ? (y - ty) : (thumb_h * 0.5f);
            on_mouse_move(x, y);
            return;
        }
    }

    // Scrollbar thumb drag
    if (modal_ == ModalKind::None && content_height_ > viewport_height_ + 2.0f) {
        D2D1_RECT_F sb_hit{scrollbar_track_.left - 6.0f, scrollbar_track_.top, scrollbar_track_.right + 6.0f, scrollbar_track_.bottom};
        if (pt_in_rect(x, y, sb_hit)) {
            const float track_h = std::max(1.0f, scrollbar_track_.bottom - scrollbar_track_.top);
            const float thumb_h = std::max(28.0f, track_h * (viewport_height_ / content_height_));
            const float ratio = scroll_y_ / std::max(1.0f, content_height_ - viewport_height_);
            const float ty = scrollbar_track_.top + ratio * (track_h - thumb_h);
            dragging_scrollbar_ = true;
            scrollbar_drag_offset_ = (y >= ty && y <= ty + thumb_h) ? (y - ty) : (thumb_h * 0.5f);
            on_mouse_move(x, y);
            return;
        }
    }

    for (auto it = fields_.rbegin(); it != fields_.rend(); ++it) {
        if (pt_in_rect(x, y, it->rect)) {
            const TextFieldId id = it->id;
            const bool extend = focused_field_ == id && (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            const uint64_t now_ms = GetTickCount64();
            const bool again = now_ms - last_click_ms_ <= GetDoubleClickTime() && std::abs(x - last_click_x_) < 4.0f && std::abs(y - last_click_y_) < 4.0f;
            click_run_ = again ? click_run_ + 1 : 1;
            last_click_ms_ = now_ms;
            last_click_x_ = x;
            last_click_y_ = y;
            focused_field_ = id;
            if (const auto* buf = active_field_buffer()) {
                // Twice selects a word, three times everything
                text_edit::State& st = edit_state();
                const size_t at = field_position(id, x, y);
                if (click_run_ >= 3) select_all_text();
                else if (click_run_ == 2) std::tie(st.anchor, st.caret) = text_edit::word_at(*buf, at);
                else text_edit::move_to(st, *buf, at, extend);
                caret_ms_ = now_ms;
                dragging_text_ = click_run_ == 1;
            }
            if (is_app_rule_field(id) && !(suggest_.open && suggest_.field == id)) open_app_suggestions(id, /*typing=*/false);
            request_redraw();
            return;
        }
    }
    focused_field_ = TextFieldId::None;
    caret_to_end();

    for (auto it = sliders_.rbegin(); it != sliders_.rend(); ++it) {
        D2D1_RECT_F hit = it->rect;
        hit.top -= 8.0f; hit.bottom += 8.0f;
        if (pt_in_rect(x, y, hit)) {
            const PadConfig& cfg = (modal_ == ModalKind::NewBlock || modal_ == ModalKind::NewHabit) ? comp_pad_ : settings_.default_pad;
            if (it->is_dual) {
                const float w = std::max(1.0f, it->rect.right - it->rect.left);
                const float lo_x = it->rect.left + ((cfg.min_hz - it->min_val) / (it->max_val - it->min_val)) * w;
                const float hi_x = it->rect.left + ((cfg.max_hz - it->min_val) / (it->max_val - it->min_val)) * w;
                dragging_slider_ = (std::abs(x - lo_x) <= std::abs(x - hi_x)) ? SliderId::PitchMin : SliderId::PitchMax;
            } else {
                dragging_slider_ = it->id;
            }
            dragging_slider_meta_ = *it;
            update_slider_from_x(dragging_slider_, x, *it);
            return;
        }
    }

    // Record pressed button — activate on WM_LBUTTONUP (standard desktop & KDE HIG behavior)
    for (auto it = buttons_.rbegin(); it != buttons_.rend(); ++it) {
        if (pt_in_rect(x, y, it->rect)) {
            if (it->enabled) pressed_btn_hash_ = it->hash;
            request_redraw();
            return;
        }
    }
    request_redraw();
}

void AppWindow::on_mouse_up(float x, float y) {
    mouse_x_ = x;
    mouse_y_ = y;
    if (dragging_text_) {
        dragging_text_ = false;
        return;
    }
    if (dragging_modal_scrollbar_) {
        dragging_modal_scrollbar_ = false;
        return;
    }
    if (dragging_scrollbar_) {
        dragging_scrollbar_ = false;
        return;
    }
    if (dragging_cal_scrollbar_) {
        dragging_cal_scrollbar_ = false;
        request_redraw();
        return;
    }
    if (cal_drag_.mode != CalDragMode::None && !cal_drag_.pending) {
        cal_mouse_up(x, y);
        request_redraw();
        return;
    }
    if (dragging_slider_ != SliderId::None) {
        dragging_slider_ = SliderId::None;
        if (modal_ == ModalKind::NewBlock || modal_ == ModalKind::NewHabit) {
            play_pad_preview(comp_pad_);
        } else {
            persist_settings();
            play_pad_preview(settings_.default_pad);
        }
        return;
    }
    const uint64_t pressed = pressed_btn_hash_;
    pressed_btn_hash_ = 0;
    if (pressed != 0) {
        for (auto it = buttons_.rbegin(); it != buttons_.rend(); ++it) {
            if (pt_in_rect(x, y, it->rect)) {
                if (it->hash == pressed && it->enabled && it->on_click) {
                    auto cb = it->on_click;
                    cb();
                }
                break;
            }
        }
    }
    request_redraw();
}

} // namespace lucent::win
