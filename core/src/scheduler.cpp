#include "lucent/scheduler.hpp"
#include "lucent/pad_synth.hpp"

#include <algorithm>
#include <cstdio>
#include <ctime>

namespace lucent {

namespace {

std::tm to_local_tm(int64_t epoch_s) {
    std::time_t tt = static_cast<std::time_t>(epoch_s);
    std::tm out{};
#ifdef _WIN32
    localtime_s(&out, &tt);
#else
    localtime_r(&tt, &out);
#endif
    return out;
}

std::string format_mmss(int secs) {
    if (secs < 0) secs = 0;
    char buf[24]{};
    std::snprintf(buf, sizeof(buf), "%02d:%02d", secs / 60, secs % 60);
    return std::string(buf);
}

} // namespace

SchedulerEngine::SchedulerEngine(SqliteStore& store) : store_(store) {}

void SchedulerEngine::sync_from_store(int64_t now_epoch_s) {
    const auto tasks = store_.list_tasks();
    for (const auto& t : tasks) {
        if (t.active && !t.completed) {
            session_.active = true;
            session_.running = true;
            session_.tiny_mode = false;
            session_.extended_from_tiny = false;
            session_.soft_ended = false;
            session_.task_id = t.id;
            session_.source_kind = "block";
            session_.habit_anchor.clear();
            session_.title = t.title;
            session_.context_cluster = (!t.context_cluster.empty() && t.context_cluster != "general") ? t.context_cluster : t.title;
            session_.definition_of_done = t.definition_of_done;
            session_.tiny_action = t.tiny_action;
            session_.launch_target = t.launch_target;
            session_.allowed_apps = t.allowed_apps;
            session_.bucket = t.bucket;
            session_.strictness = t.strictness;
            session_.pad = PadSynth::sanitized(t.pad);
            session_.total_seconds = std::max(60, t.duration_minutes * 60);
            session_.remaining_seconds = session_.total_seconds;
            session_.elapsed_seconds = 0;
            session_.started_epoch_s = now_epoch_s;
            return;
        }
    }
    session_.active = false;
    session_.running = false;
}

bool SchedulerEngine::start_task(const std::string& task_id, bool tiny_5min, int64_t now_epoch_s) {
    const auto task_opt = store_.get_task(task_id);
    if (!task_opt.has_value()) return false;
    const auto& t = *task_opt;
    store_.set_active_task(t.id);

    session_.active = true;
    session_.running = true;
    session_.tiny_mode = tiny_5min;
    session_.extended_from_tiny = false;
    session_.soft_ended = false;
    session_.task_id = t.id;
    session_.source_kind = "block";
    session_.habit_anchor.clear();
    session_.title = tiny_5min ? (t.title + " (5 min)") : t.title;
    session_.context_cluster = (!t.context_cluster.empty() && t.context_cluster != "general") ? t.context_cluster : t.title;
    session_.definition_of_done = t.definition_of_done;
    session_.tiny_action = t.tiny_action;
    session_.launch_target = t.launch_target;
    session_.allowed_apps = t.allowed_apps;
    session_.bucket = t.bucket;
    session_.strictness = t.strictness;
    session_.pad = PadSynth::sanitized(t.pad);
    session_.total_seconds = tiny_5min ? 300 : std::max(60, t.duration_minutes * 60);
    session_.remaining_seconds = session_.total_seconds;
    session_.elapsed_seconds = 0;
    session_.started_epoch_s = now_epoch_s;
    return true;
}

void SchedulerEngine::start_ad_hoc(
    const std::string& title, const std::string& tiny_action,
    const std::string& launch_target, LifeBucket bucket,
    Strictness strictness, int duration_minutes,
    const PadConfig& pad, bool tiny_5min, int64_t now_epoch_s,
    const std::string& source_kind, const std::string& habit_anchor) {
    session_.active = true;
    session_.running = true;
    session_.tiny_mode = tiny_5min;
    session_.extended_from_tiny = false;
    session_.soft_ended = false;
    session_.task_id.clear();
    session_.source_kind = source_kind.empty() ? "ad_hoc" : source_kind;
    session_.habit_anchor = habit_anchor;
    session_.title = title;
    session_.context_cluster = title;
    session_.definition_of_done.clear();
    session_.tiny_action = tiny_action;
    session_.launch_target = launch_target;
    session_.allowed_apps.clear();
    session_.bucket = bucket;
    session_.strictness = strictness;
    session_.pad = PadSynth::sanitized(pad);
    session_.total_seconds = tiny_5min ? 300 : std::max(60, duration_minutes * 60);
    session_.remaining_seconds = session_.total_seconds;
    session_.elapsed_seconds = 0;
    session_.started_epoch_s = now_epoch_s;
}

void SchedulerEngine::pause() noexcept {
    session_.running = false;
}

void SchedulerEngine::resume() noexcept {
    if (session_.active && !session_.soft_ended) {
        session_.running = true;
    }
}

void SchedulerEngine::extend_minutes(int minutes) noexcept {
    if (!session_.active || minutes <= 0) return;
    if (session_.tiny_mode) {
        session_.extended_from_tiny = true;
    }
    const int add_sec = minutes * 60;
    session_.remaining_seconds += add_sec;
    session_.total_seconds += add_sec;
    session_.soft_ended = false;
    session_.running = true;
}

void SchedulerEngine::complete_active(int64_t now_epoch_s, int reset_hour_local) {
    if (session_.active) {
        const int64_t ended_s = (now_epoch_s > 0) ? now_epoch_s : static_cast<int64_t>(std::time(nullptr));
        const std::string ended_day = SqliteStore::compute_day_bucket(ended_s, reset_hour_local);
        if (!session_.task_id.empty()) {
            store_.mark_task_completed_for_day(session_.task_id, ended_day);
        }
        const int64_t dur_s = session_.soft_ended
            ? std::max<int64_t>(60, session_.total_seconds)
            : std::max<int64_t>(60, session_.elapsed_seconds);
        SessionLog log{};
        log.day_bucket = ended_day;
        log.started_epoch_s = (session_.started_epoch_s > 0) ? session_.started_epoch_s : (ended_s - dur_s);
        log.ended_epoch_s = ended_s;
        log.duration_sec = dur_s;
        log.title = session_.title.empty() ? "Focus Session" : session_.title;
        log.bucket = session_.bucket;
        log.strictness = session_.strictness;
        log.tiny_mode = session_.tiny_mode;
        log.completed = true;
        log.source_kind = session_.source_kind.empty() ? "block" : session_.source_kind;
        log.extended_from_tiny = session_.extended_from_tiny || (session_.tiny_mode && dur_s >= 360);
        store_.add_session_log(log);

        if (log.source_kind == "habit") {
            store_.add_milestone_event(MilestoneEvent{
                0, log.day_bucket, ended_s, "habit_done", log.title, session_.habit_anchor
            });
        }
    }
    session_.active = false;
    session_.running = false;
    session_.soft_ended = false;
    session_.extended_from_tiny = false;
}

void SchedulerEngine::stop_active(int64_t now_epoch_s, int reset_hour_local, bool log_partial) {
    // Credit real partial focus effort (>= 3 min) so early stops or Park & Close never erase progress
    if (log_partial && session_.active && session_.elapsed_seconds >= 180) {
        const int64_t ended_s = (now_epoch_s > 0) ? now_epoch_s : static_cast<int64_t>(std::time(nullptr));
        const int64_t dur_s = static_cast<int64_t>(session_.elapsed_seconds);
        SessionLog log{};
        log.day_bucket = SqliteStore::compute_day_bucket(ended_s, reset_hour_local);
        log.started_epoch_s = (session_.started_epoch_s > 0) ? session_.started_epoch_s : (ended_s - dur_s);
        log.ended_epoch_s = ended_s;
        log.duration_sec = dur_s;
        log.title = session_.title.empty() ? "Focus Session" : session_.title;
        log.bucket = session_.bucket;
        log.strictness = session_.strictness;
        log.tiny_mode = session_.tiny_mode;
        log.completed = false;
        log.source_kind = session_.source_kind.empty() ? "block" : session_.source_kind;
        log.extended_from_tiny = session_.extended_from_tiny || (session_.tiny_mode && dur_s >= 360);
        store_.add_session_log(log);
    }
    session_.active = false;
    session_.running = false;
    session_.soft_ended = false;
    session_.extended_from_tiny = false;
}

SchedulerTickResult SchedulerEngine::fast_forward_seconds(int seconds, int64_t now_epoch_s) {
    if (seconds <= 0) return {};
    return tick(seconds, now_epoch_s);
}

SchedulerTickResult SchedulerEngine::tick(int dt_sec, int64_t now_epoch_s, int reset_hour_local) {
    SchedulerTickResult res{};
    if (dt_sec > 0 && session_.active && session_.running && !session_.soft_ended) {
        session_.elapsed_seconds += dt_sec;
        session_.remaining_seconds -= dt_sec;
        if (session_.remaining_seconds <= 0) {
            session_.remaining_seconds = 0;
            session_.running = false;
            session_.soft_ended = true;
            res.soft_block_ended = true;
        }
    }

    // Check clock-based tasks & habits due right now (within 0..59s window)
    const std::tm now_tm = to_local_tm(now_epoch_s);
    char hhmm[8]{};
    std::snprintf(hhmm, sizeof(hhmm), "%02d:%02d", now_tm.tm_hour, now_tm.tm_min);
    const std::string now_hhmm(hhmm);
    const std::string day_key = SqliteStore::compute_day_bucket(now_epoch_s, 0);
    const std::string logical_day = SqliteStore::compute_day_bucket(now_epoch_s, reset_hour_local);

    for (const auto& t : store_.list_tasks()) {
        if (t.status == "parked_tomorrow") continue;
        if (task_completed_for_day(t, logical_day)) continue;
        if (!task_scheduled_on_wday(t, now_tm.tm_wday)) continue;
        bool due = false;
        const bool repeating = task_is_repeating(t);
        if (!repeating && t.scheduled_epoch_s > 0) {
            due = (now_epoch_s >= t.scheduled_epoch_s && now_epoch_s < t.scheduled_epoch_s + 60);
        } else if (t.start_time == now_hhmm) {
            due = true;
        }
        if (!due) continue;
        const std::string key = (!repeating && t.scheduled_epoch_s > 0)
            ? ("task::" + t.id + "::" + std::to_string(t.scheduled_epoch_s))
            : ("task::" + t.id + "::" + day_key + "::" + now_hhmm);
        if (!store_.has_reminder_fired(key) && fired_clock_keys_.insert(key).second) {
            store_.mark_reminder_fired(key, now_epoch_s);
            ReminderEvent ev{};
            ev.id = SqliteStore::generate_id("rem");
            ev.source_id = t.id;
            ev.is_habit = false;
            ev.title = t.title;
            ev.tiny_action = t.tiny_action.empty() ? "Start for 5 minutes" : t.tiny_action;
            ev.launch_target = t.launch_target;
            ev.strictness = t.strictness;
            ev.bucket = t.bucket;
            ev.duration_minutes = t.duration_minutes;
            ev.pad = t.pad;
            ev.trigger_reason = t.start_time;
            ev.fire_epoch_s = now_epoch_s;
            res.fired_reminders.push_back(std::move(ev));
        }
    }

    for (const auto& h : store_.list_habits()) {
        if (!h.enabled || h.trigger_type != TriggerType::Clock) continue;
        if (h.trigger_spec != now_hhmm) continue;
        const std::string key = "habit::" + h.id + "::" + day_key + "::" + now_hhmm;
        if (!store_.has_reminder_fired(key) && fired_clock_keys_.insert(key).second) {
            store_.mark_reminder_fired(key, now_epoch_s);
            store_.mark_habit_fired(h.id, now_epoch_s);
            ReminderEvent ev{};
            ev.id = SqliteStore::generate_id("rem");
            ev.source_id = h.id;
            ev.is_habit = true;
            ev.title = h.title;
            ev.tiny_action = h.tiny_action.empty() ? "Start for 5 minutes" : h.tiny_action;
            ev.launch_target = h.launch_target;
            ev.strictness = h.strictness;
            ev.bucket = h.bucket;
            ev.duration_minutes = h.duration_minutes;
            ev.pad = h.pad;
            ev.trigger_reason = h.trigger_spec;
            ev.fire_epoch_s = now_epoch_s;
            res.fired_reminders.push_back(std::move(ev));
        }
    }

    return res;
}

MissedRemindersResult SchedulerEngine::collect_missed_reminders(
    int64_t now_epoch_s, int recent_window_sec, int reset_hour_local) {
    MissedRemindersResult out{};
    const std::string day_key = SqliteStore::compute_day_bucket(now_epoch_s, 0);
    const std::string logical_day = SqliteStore::compute_day_bucket(now_epoch_s, reset_hour_local);

    const std::tm now_tm = to_local_tm(now_epoch_s);
    for (const auto& t : store_.list_tasks()) {
        if (t.status == "parked_tomorrow") continue;
        if (task_completed_for_day(t, logical_day)) continue;
        if (!task_scheduled_on_wday(t, now_tm.tm_wday)) continue;
        const bool repeating = task_is_repeating(t);
        int64_t sched_s = repeating ? 0 : t.scheduled_epoch_s;
        if (sched_s <= 0) {
            sched_s = today_epoch_for_hhmm(t.start_time, now_epoch_s);
        }
        if (sched_s <= 0 || sched_s > now_epoch_s) continue;

        const int64_t missed_sec = now_epoch_s - sched_s;
        const std::string key = (!repeating && t.scheduled_epoch_s > 0)
            ? ("task::" + t.id + "::" + std::to_string(t.scheduled_epoch_s))
            : ("task::" + t.id + "::" + day_key + "::" + t.start_time);

        if (store_.has_reminder_fired(key) || fired_clock_keys_.count(key) > 0) continue;

        store_.mark_reminder_fired(key, now_epoch_s);
        fired_clock_keys_.insert(key);

        const std::string sched_day = SqliteStore::compute_day_bucket(sched_s, reset_hour_local);
        if (sched_day == logical_day && missed_sec <= recent_window_sec) {
            const int mins_late = static_cast<int>(missed_sec / 60);
            ReminderEvent ev{};
            ev.id = SqliteStore::generate_id("rem");
            ev.source_id = t.id;
            ev.is_habit = false;
            ev.title = t.title;
            ev.tiny_action = t.tiny_action.empty() ? "Start for 5 minutes" : t.tiny_action;
            ev.launch_target = t.launch_target;
            ev.strictness = t.strictness;
            ev.bucket = t.bucket;
            ev.duration_minutes = t.duration_minutes;
            ev.pad = t.pad;
            ev.trigger_reason = (mins_late <= 0)
                ? t.start_time
                : ("Missed " + std::to_string(mins_late) + " min ago (" + t.start_time + ")");
            ev.fire_epoch_s = now_epoch_s;
            out.fire_now.push_back(std::move(ev));
        } else {
            out.stale_carryover_titles.push_back(t.title);
        }
    }

    for (const auto& h : store_.list_habits()) {
        if (!h.enabled || h.trigger_type != TriggerType::Clock) continue;
        const int64_t sched_s = today_epoch_for_hhmm(h.trigger_spec, now_epoch_s);
        if (sched_s <= 0 || sched_s > now_epoch_s) continue;
        const int64_t missed_sec = now_epoch_s - sched_s;
        if (missed_sec > recent_window_sec) continue;
        if (h.last_fired_epoch_s >= sched_s) continue;

        const std::string key = "habit::" + h.id + "::" + day_key + "::" + h.trigger_spec;
        if (store_.has_reminder_fired(key) || fired_clock_keys_.count(key) > 0) continue;

        store_.mark_reminder_fired(key, now_epoch_s);
        fired_clock_keys_.insert(key);
        store_.mark_habit_fired(h.id, now_epoch_s);

        const int mins_late = static_cast<int>(missed_sec / 60);
        ReminderEvent ev{};
        ev.id = SqliteStore::generate_id("rem");
        ev.source_id = h.id;
        ev.is_habit = true;
        ev.title = h.title;
        ev.tiny_action = h.tiny_action.empty() ? "Start for 5 minutes" : h.tiny_action;
        ev.launch_target = h.launch_target;
        ev.strictness = h.strictness;
        ev.bucket = h.bucket;
        ev.duration_minutes = h.duration_minutes;
        ev.pad = h.pad;
        ev.trigger_reason = (mins_late <= 0)
            ? h.trigger_spec
            : ("Missed " + std::to_string(mins_late) + " min ago (" + h.trigger_spec + ")");
        ev.fire_epoch_s = now_epoch_s;
        out.fire_now.push_back(std::move(ev));
    }

    return out;
}

PowerResumeResult SchedulerEngine::handle_power_resume(
    int64_t real_sleep_sec, int64_t now_epoch_s, int reset_hour_local) {
    PowerResumeResult res{};
    if (session_.active) {
        const std::string start_day = SqliteStore::compute_day_bucket(session_.started_epoch_s, reset_hour_local);
        const std::string now_day = SqliteStore::compute_day_bucket(now_epoch_s, reset_hour_local);
        // Crossed 4 AM day boundary OR slept > 15 minutes -> close stale session cleanly
        if (start_day != now_day || real_sleep_sec >= 900) {
            stop_active(now_epoch_s, reset_hour_local, true);
            res.closed_stale_session = true;
        } else if (real_sleep_sec >= 30 && session_.running) {
            pause();
            res.paused_short_sleep = true;
        }
    }
    res.missed = collect_missed_reminders(now_epoch_s, 3600, reset_hour_local);
    return res;
}

std::vector<ReminderEvent> SchedulerEngine::fire_anchor_event(
    TriggerType trigger, int64_t now_epoch_s, bool ignore_cooldown) {
    std::vector<ReminderEvent> out;
    constexpr int64_t kCooldownSec = 4 * 3600; // Prevent spam within 4 hours

    for (const auto& h : store_.list_habits()) {
        if (!h.enabled || h.trigger_type != trigger) continue;
        if (!ignore_cooldown && h.last_fired_epoch_s > 0 && (now_epoch_s - h.last_fired_epoch_s) < kCooldownSec) {
            continue;
        }
        store_.mark_habit_fired(h.id, now_epoch_s);
        ReminderEvent ev{};
        ev.id = SqliteStore::generate_id("rem");
        ev.source_id = h.id;
        ev.is_habit = true;
        ev.title = h.title;
        ev.tiny_action = h.tiny_action.empty() ? "Start for 5 minutes" : h.tiny_action;
        ev.launch_target = h.launch_target;
        ev.strictness = h.strictness;
        ev.bucket = h.bucket;
        ev.duration_minutes = h.duration_minutes;
        ev.pad = h.pad;
        ev.trigger_reason = trigger_type_label(trigger);
        ev.fire_epoch_s = now_epoch_s;
        out.push_back(std::move(ev));
    }
    return out;
}

bool SchedulerEngine::parse_hhmm(const std::string& hhmm, int& out_hour, int& out_min) {
    if (hhmm.size() < 4 || hhmm.size() > 5) return false;
    const size_t colon = hhmm.find(':');
    if (colon == std::string::npos) return false;
    try {
        const int h = std::stoi(hhmm.substr(0, colon));
        const int m = std::stoi(hhmm.substr(colon + 1));
        if (h < 0 || h > 23 || m < 0 || m > 59) return false;
        out_hour = h;
        out_min = m;
        return true;
    } catch (...) {
        return false;
    }
}

std::string SchedulerEngine::compute_end_hhmm(const std::string& start_hhmm, int duration_minutes) {
    int h = 0, m = 0;
    if (!parse_hhmm(start_hhmm, h, m)) return start_hhmm;
    const int total = ((h * 60 + m + std::max(0, duration_minutes)) % (24 * 60) + (24 * 60)) % (24 * 60);
    char buf[8]{};
    std::snprintf(buf, sizeof(buf), "%02d:%02d", total / 60, total % 60);
    return std::string(buf);
}

int64_t SchedulerEngine::today_epoch_for_hhmm(const std::string& hhmm, int64_t now_epoch_s) {
    int h = 0, m = 0;
    if (!parse_hhmm(hhmm, h, m)) return 0;

    std::tm tm_val = to_local_tm(now_epoch_s);
    tm_val.tm_hour = h;
    tm_val.tm_min = m;
    tm_val.tm_sec = 0;
    tm_val.tm_isdst = -1;
    const std::time_t cand = std::mktime(&tm_val);
    if (cand == static_cast<std::time_t>(-1)) return 0;
    return static_cast<int64_t>(cand);
}

int64_t SchedulerEngine::next_epoch_for_hhmm(const std::string& hhmm, int64_t now_epoch_s) {
    int h = 0, m = 0;
    if (!parse_hhmm(hhmm, h, m)) return 0;

    std::tm tm_val = to_local_tm(now_epoch_s);
    tm_val.tm_hour = h;
    tm_val.tm_min = m;
    tm_val.tm_sec = 0;
    tm_val.tm_isdst = -1;
    std::time_t cand = std::mktime(&tm_val);
    if (cand == static_cast<std::time_t>(-1)) return 0;
    if (static_cast<int64_t>(cand) <= now_epoch_s) {
        tm_val.tm_mday += 1;
        tm_val.tm_isdst = -1;
        cand = std::mktime(&tm_val);
    }
    return static_cast<int64_t>(cand);
}

int SchedulerEngine::local_wday(int64_t now_epoch_s) {
    return to_local_tm(now_epoch_s).tm_wday;
}

int64_t SchedulerEngine::next_epoch_for_task(const TaskBlock& task, int64_t now_epoch_s, int reset_hour_local) {
    if (!task_is_repeating(task)) {
        if (task.completed) return 0;
        return task.scheduled_epoch_s > now_epoch_s
            ? task.scheduled_epoch_s
            : next_epoch_for_hhmm(task.start_time, now_epoch_s);
    }
    int h = 0, m = 0;
    if (!parse_hhmm(task.start_time, h, m)) return 0;
    const std::string today_logical = SqliteStore::compute_day_bucket(now_epoch_s, reset_hour_local);

    for (int offset = 0; offset <= 7; ++offset) {
        std::tm tm_val = to_local_tm(now_epoch_s);
        tm_val.tm_mday += offset;
        tm_val.tm_hour = h;
        tm_val.tm_min = m;
        tm_val.tm_sec = 0;
        tm_val.tm_isdst = -1;
        const std::time_t cand = std::mktime(&tm_val);
        if (cand == static_cast<std::time_t>(-1)) continue;
        const int64_t cand_s = static_cast<int64_t>(cand);
        if (cand_s <= now_epoch_s) continue;
        if (!task_scheduled_on_wday(task, tm_val.tm_wday)) continue;
        const std::string cand_day = SqliteStore::compute_day_bucket(cand_s, reset_hour_local);
        if (cand_day == today_logical && task_completed_for_day(task, today_logical)) continue;
        return cand_s;
    }
    return 0;
}

std::vector<ReminderEvent> SchedulerEngine::upcoming_clock_reminders(int64_t now_epoch_s, int reset_hour_local) const {
    std::vector<ReminderEvent> out;

    for (const auto& t : store_.list_tasks()) {
        if (t.status == "parked_tomorrow") continue;
        if (!task_is_repeating(t) && t.completed) continue;
        const int64_t fire_at = next_epoch_for_task(t, now_epoch_s, reset_hour_local);
        if (fire_at <= now_epoch_s) continue;
        ReminderEvent ev{};
        ev.id = "sched_task_" + t.id;
        ev.source_id = t.id;
        ev.is_habit = false;
        ev.title = t.title;
        ev.tiny_action = t.tiny_action.empty() ? "Start for 5 minutes" : t.tiny_action;
        ev.launch_target = t.launch_target;
        ev.strictness = t.strictness;
        ev.bucket = t.bucket;
        ev.duration_minutes = t.duration_minutes;
        ev.pad = t.pad;
        ev.trigger_reason = "Scheduled " + t.start_time;
        ev.fire_epoch_s = fire_at;
        out.push_back(std::move(ev));
    }

    for (const auto& h : store_.list_habits()) {
        if (!h.enabled || h.trigger_type != TriggerType::Clock) continue;
        const int64_t fire_at = next_epoch_for_hhmm(h.trigger_spec, now_epoch_s);
        if (fire_at <= now_epoch_s) continue;
        ReminderEvent ev{};
        ev.id = "sched_habit_" + h.id;
        ev.source_id = h.id;
        ev.is_habit = true;
        ev.title = h.title;
        ev.tiny_action = h.tiny_action.empty() ? "Start for 5 minutes" : h.tiny_action;
        ev.launch_target = h.launch_target;
        ev.strictness = h.strictness;
        ev.bucket = h.bucket;
        ev.duration_minutes = h.duration_minutes;
        ev.pad = h.pad;
        ev.trigger_reason = h.trigger_spec;
        ev.fire_epoch_s = fire_at;
        out.push_back(std::move(ev));
    }

    std::sort(out.begin(), out.end(), [](const ReminderEvent& a, const ReminderEvent& b) {
        return a.fire_epoch_s < b.fire_epoch_s;
    });
    return out;
}

std::optional<ReminderEvent> SchedulerEngine::next_scheduled_reminder(int64_t now_epoch_s) const {
    auto list = upcoming_clock_reminders(now_epoch_s);
    if (list.empty()) return std::nullopt;
    return list.front();
}

SightlineStatus SchedulerEngine::compute_sightline_status(
    int64_t now_epoch_s, bool off_duty, int lead_seconds) const {
    SightlineStatus st{};
    if (session_.active) {
        st.should_show = true;
        st.is_active = true;
        st.is_running = session_.running;
        st.title = session_.title;
        if (session_.soft_ended) {
            st.timing = "Complete";
        } else {
            st.timing = session_.running ? format_mmss(session_.remaining_seconds) : "Paused";
        }
        return st;
    }
    if (off_duty) {
        return st;
    }
    const auto next = next_scheduled_reminder(now_epoch_s);
    if (next.has_value()) {
        const int64_t diff = next->fire_epoch_s - now_epoch_s;
        if (diff > 0 && diff < static_cast<int64_t>(lead_seconds)) {
            st.should_show = true;
            st.is_active = false;
            st.is_running = false;
            st.title = next->title;
            if (diff < 60) {
                st.timing = "in " + std::to_string(diff) + " s";
            } else {
                const int mins = static_cast<int>((diff + 59) / 60);
                st.timing = "in " + std::to_string(mins) + " min";
            }
        }
    }
    return st;
}

std::string SchedulerEngine::build_sightline_cue(int64_t now_epoch_s, bool off_duty) const {
    const SightlineStatus st = compute_sightline_status(now_epoch_s, off_duty, 300);
    if (st.should_show) {
        return st.title + " " + st.timing;
    }
    return "";
}

std::optional<ShelfItem> SchedulerEngine::pick_free_time_suggestion(
    bool prefer_fun, int max_minutes, int offset_index) const {
    auto items = store_.list_shelf_items();
    std::vector<ShelfItem> preferred;
    std::vector<ShelfItem> fallback;

    for (const auto& s : items) {
        if (s.completed) continue;
        const bool is_fun_or_hobby = (s.kind == ShelfKind::ToWatch || s.kind == ShelfKind::ToPlay || s.kind == ShelfKind::Hobby);
        const bool fits_time = (max_minutes <= 0) || (s.est_minutes <= max_minutes);
        if (prefer_fun == is_fun_or_hobby && fits_time) {
            preferred.push_back(s);
        } else {
            fallback.push_back(s);
        }
    }

    const auto& pool = !preferred.empty() ? preferred : fallback;
    if (pool.empty()) return std::nullopt;
    const size_t idx = static_cast<size_t>(std::max(0, offset_index)) % pool.size();
    return pool[idx];
}

} // namespace lucent
