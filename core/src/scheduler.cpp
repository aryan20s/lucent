#include "lucent/scheduler.hpp"
#include "lucent/pad_synth.hpp"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <type_traits>

namespace lucent {

namespace {

constexpr int kTinySeconds = 300;
constexpr const char* kDefaultTinyAction = "Start for 5 minutes";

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

// A running timer with everything else at its default, so no field can leak from a previous session.
ActiveSession fresh_session(bool tiny_5min, int duration_minutes, int64_t now_epoch_s) {
    ActiveSession s{};
    s.active = true;
    s.running = true;
    s.tiny_mode = tiny_5min;
    s.total_seconds = tiny_5min ? kTinySeconds : std::max(60, duration_minutes * 60);
    s.remaining_seconds = s.total_seconds;
    s.started_epoch_s = now_epoch_s;
    return s;
}

ActiveSession session_for_task(const TaskBlock& t, bool tiny_5min, int64_t now_epoch_s) {
    ActiveSession s = fresh_session(tiny_5min, t.duration_minutes, now_epoch_s);
    s.task_id = t.id;
    s.source_kind = "block";
    s.title = tiny_5min ? (t.title + " (5 min)") : t.title;
    s.context_cluster = (!t.context_cluster.empty() && t.context_cluster != "general") ? t.context_cluster : t.title;
    s.definition_of_done = t.definition_of_done;
    s.tiny_action = t.tiny_action;
    s.launch_target = t.launch_target;
    s.allowed_apps = t.allowed_apps;
    s.bucket = t.bucket;
    s.strictness = t.strictness;
    s.pad = PadSynth::sanitized(t.pad);
    return s;
}

// TaskBlock and HabitTrigger share every field a reminder needs.
template <typename Source>
ReminderEvent make_reminder(std::string id, const Source& src, std::string trigger_reason, int64_t fire_epoch_s) {
    ReminderEvent ev{};
    ev.id = std::move(id);
    ev.source_id = src.id;
    ev.is_habit = std::is_same_v<Source, HabitTrigger>;
    ev.title = src.title;
    ev.tiny_action = src.tiny_action.empty() ? kDefaultTinyAction : src.tiny_action;
    ev.launch_target = src.launch_target;
    ev.strictness = src.strictness;
    ev.bucket = src.bucket;
    ev.duration_minutes = src.duration_minutes;
    ev.pad = src.pad;
    ev.trigger_reason = std::move(trigger_reason);
    ev.fire_epoch_s = fire_epoch_s;
    return ev;
}

std::string late_reason(const std::string& spec, int64_t missed_sec) {
    const int mins_late = static_cast<int>(missed_sec / 60);
    return (mins_late <= 0) ? spec : ("Missed " + std::to_string(mins_late) + " min ago (" + spec + ")");
}

// A one-off block saved before dates had only its start instant.
bool legacy_instant(const TaskBlock& t) noexcept {
    return !task_is_repeating(t) && t.start_date.empty() && t.scheduled_epoch_s > 0;
}

// A legacy instant fires once; every other start fires once per calendar day and start time.
std::string occurrence_key(const TaskBlock& t, const Occurrence& o) {
    return legacy_instant(t)
        ? ("task::" + t.id + "::" + std::to_string(t.scheduled_epoch_s))
        : ("task::" + t.id + "::" + day_key(o.day) + "::" + hhmm_of(o.start_min));
}

// The block as it runs on one occurrence (a day changed on its own may have its own length).
TaskBlock as_occurrence(const TaskBlock& t, const Occurrence& o) {
    TaskBlock out = t;
    out.duration_minutes = o.duration_min;
    out.start_time = hhmm_of(o.start_min);
    return out;
}

// The next start of `t` after `after_s`, passing over the rest of a logical day already completed.
Occurrence next_task_occurrence(const TaskBlock& t, int64_t after_s, int reset_hour_local) {
    if (!task_is_repeating(t)) {
        if (t.completed) return {};
        if (t.start_date.empty() && t.scheduled_epoch_s <= 0) {
            // Undated: the next time its start comes round, as before dates existed
            const int64_t at = SchedulerEngine::next_epoch_for_hhmm(t.start_time, after_s);
            if (at <= 0) return {};
            const int m = std::max(0, minute_of_day(t.start_time));
            return {local_day_of(at), local_day_of(at), m, std::max(1, t.duration_minutes), false, at};
        }
        return next_occurrence_after(t, after_s, after_s);
    }
    const std::string today_logical = SqliteStore::compute_day_bucket(after_s, reset_hour_local);
    const bool done_today = task_completed_for_day(t, today_logical);
    int64_t after = after_s;
    for (int guard = 0; guard < 64; ++guard) {
        const Occurrence o = next_occurrence_after(t, after, after_s);
        if (o.start_epoch_s <= 0) return {};
        if (done_today && SqliteStore::compute_day_bucket(o.start_epoch_s, reset_hour_local) == today_logical) {
            after = o.start_epoch_s;
            continue;
        }
        return o;
    }
    return {};
}

std::string habit_fire_key(const HabitTrigger& h, const std::string& day_key) {
    return "habit::" + h.id + "::" + day_key + "::" + h.trigger_spec;
}

} // namespace

SchedulerEngine::SchedulerEngine(SqliteStore& store, int reset_hour_local)
    : store_(store), reset_hour_(reset_hour_local) {}

std::string SchedulerEngine::day_bucket(int64_t epoch_s) const {
    return SqliteStore::compute_day_bucket(epoch_s, reset_hour_);
}

void SchedulerEngine::sync_from_store(int64_t now_epoch_s) {
    for (const auto& t : store_.list_tasks()) {
        if (t.active && !t.completed) {
            session_ = session_for_task(t, t.active_tiny, now_epoch_s);
            return;
        }
    }
    session_.active = false;
    session_.running = false;
}

bool SchedulerEngine::is_session_task(const std::string& task_id) const noexcept {
    return session_.active && !task_id.empty() && session_.task_id == task_id;
}

bool SchedulerEngine::start_task(const std::string& task_id, bool tiny_5min, int64_t now_epoch_s) {
    if (is_session_task(task_id)) return true;
    const auto task_opt = store_.get_task(task_id);
    if (!task_opt.has_value()) return false;
    const auto occ = occurrence_for_day(*task_opt, now_epoch_s);
    if (occ.has_value()) {
        const std::string key = occurrence_key(*task_opt, *occ);
        store_.mark_reminder_fired(key, now_epoch_s);
        fired_clock_keys_.insert(key);
    }
    store_.set_active_task(task_opt->id, tiny_5min);
    // A day changed on its own runs for its own length
    session_ = session_for_task(occ.has_value() ? as_occurrence(*task_opt, *occ) : *task_opt, tiny_5min, now_epoch_s);
    return true;
}

std::optional<Occurrence> SchedulerEngine::occurrence_for_day(const TaskBlock& t, int64_t now_epoch_s) const {
    if (legacy_instant(t)) {
        const std::tm at = to_local_tm(t.scheduled_epoch_s);
        return Occurrence{local_day_of(t.scheduled_epoch_s), local_day_of(t.scheduled_epoch_s), at.tm_hour * 60 + at.tm_min,
                          std::max(1, t.duration_minutes), false, t.scheduled_epoch_s}; // its only start
    }
    int64_t logical = 0;
    if (!parse_day_key(day_bucket(now_epoch_s), logical)) return std::nullopt;
    const int64_t from = local_epoch_at(logical, reset_hour_ * 60);
    const int64_t to = local_epoch_at(logical + 1, reset_hour_ * 60);
    const auto occs = occurrences_starting(t, from, to, now_epoch_s);
    for (const auto& o : occs) {
        if (o.start_epoch_s > now_epoch_s) return o; // later today first
    }
    if (!occs.empty()) return occs.back();
    return std::nullopt;
}

bool SchedulerEngine::occurrence_consumed(const TaskBlock& t, const Occurrence& o) const {
    const std::string key = occurrence_key(t, o);
    return fired_clock_keys_.count(key) > 0 || store_.has_reminder_fired(key);
}

void SchedulerEngine::start_ad_hoc(
    const std::string& title, const std::string& tiny_action,
    const std::string& launch_target, LifeBucket bucket,
    Strictness strictness, int duration_minutes,
    const PadConfig& pad, bool tiny_5min, int64_t now_epoch_s,
    const std::string& source_kind, const std::string& habit_anchor) {
    store_.set_active_task(""); // An ad-hoc session replaces any active task block
    session_ = fresh_session(tiny_5min, duration_minutes, now_epoch_s);
    session_.source_kind = source_kind.empty() ? "ad_hoc" : source_kind;
    session_.habit_anchor = habit_anchor;
    session_.title = title;
    session_.context_cluster = title;
    session_.tiny_action = tiny_action;
    session_.launch_target = launch_target;
    session_.bucket = bucket;
    session_.strictness = strictness;
    session_.pad = PadSynth::sanitized(pad);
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

SessionLog SchedulerEngine::log_active_session(int64_t ended_s, int64_t dur_s, bool completed) {
    SessionLog log{};
    log.day_bucket = day_bucket(ended_s);
    log.started_epoch_s = (session_.started_epoch_s > 0) ? session_.started_epoch_s : (ended_s - dur_s);
    log.ended_epoch_s = ended_s;
    log.duration_sec = dur_s;
    log.title = session_.title.empty() ? "Focus Session" : session_.title;
    log.bucket = session_.bucket;
    log.strictness = session_.strictness;
    log.tiny_mode = session_.tiny_mode;
    log.completed = completed;
    log.source_kind = session_.source_kind.empty() ? "block" : session_.source_kind;
    log.extended_from_tiny = session_.extended_from_tiny || (session_.tiny_mode && dur_s >= 360);
    store_.add_session_log(log);
    return log;
}

void SchedulerEngine::end_session() noexcept {
    session_.active = false;
    session_.running = false;
    session_.soft_ended = false;
    session_.extended_from_tiny = false;
}

void SchedulerEngine::complete_active(int64_t now_epoch_s) {
    if (session_.active) {
        const int64_t ended_s = (now_epoch_s > 0) ? now_epoch_s : static_cast<int64_t>(std::time(nullptr));
        if (!session_.task_id.empty()) {
            store_.mark_task_completed_for_day(session_.task_id, day_bucket(ended_s));
        }
        const int64_t dur_s = std::max<int64_t>(60, session_.soft_ended ? session_.total_seconds : session_.elapsed_seconds);
        const SessionLog log = log_active_session(ended_s, dur_s, /*completed=*/true);
        if (log.source_kind == "habit") {
            store_.add_milestone_event(MilestoneEvent{
                0, log.day_bucket, ended_s, "habit_done", log.title, session_.habit_anchor
            });
        }
    }
    end_session();
}

void SchedulerEngine::stop_active(int64_t now_epoch_s, bool log_partial) {
    // Credit real partial focus effort (>= 3 min) so early stops or Park & Close never erase progress
    if (log_partial && session_.active && session_.elapsed_seconds >= 180) {
        const int64_t ended_s = (now_epoch_s > 0) ? now_epoch_s : static_cast<int64_t>(std::time(nullptr));
        log_active_session(ended_s, static_cast<int64_t>(session_.elapsed_seconds), /*completed=*/false);
    }
    // Otherwise the stopped block would be restored as active on the next launch
    if (session_.active && !session_.task_id.empty()) {
        store_.set_active_task("");
    }
    end_session();
}

SchedulerTickResult SchedulerEngine::fast_forward_seconds(int seconds, int64_t now_epoch_s) {
    if (seconds <= 0) return {};
    return tick(seconds, now_epoch_s);
}

SchedulerTickResult SchedulerEngine::tick(int dt_sec, int64_t now_epoch_s) {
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
    const std::string logical_day = day_bucket(now_epoch_s);

    for (const auto& t : store_.list_tasks()) {
        if (t.status == "parked_tomorrow") continue;
        if (task_completed_for_day(t, logical_day)) continue;
        for (const auto& o : occurrences_starting(t, now_epoch_s - 59, now_epoch_s + 1, now_epoch_s)) {
            const std::string key = occurrence_key(t, o);
            if (store_.has_reminder_fired(key) || !fired_clock_keys_.insert(key).second) continue;
            store_.mark_reminder_fired(key, now_epoch_s);
            if (is_session_task(t.id)) continue;
            res.fired_reminders.push_back(make_reminder(SqliteStore::generate_id("rem"), as_occurrence(t, o),
                                                        hhmm_of(o.start_min), now_epoch_s));
        }
    }

    for (const auto& h : store_.list_habits()) {
        if (!h.enabled || h.trigger_type != TriggerType::Clock) continue;
        if (h.trigger_spec != now_hhmm) continue;
        const std::string key = habit_fire_key(h, day_key);
        if (!store_.has_reminder_fired(key) && fired_clock_keys_.insert(key).second) {
            store_.mark_reminder_fired(key, now_epoch_s);
            store_.mark_habit_fired(h.id, now_epoch_s);
            res.fired_reminders.push_back(make_reminder(SqliteStore::generate_id("rem"), h, h.trigger_spec, now_epoch_s));
        }
    }

    return res;
}

MissedRemindersResult SchedulerEngine::collect_missed_reminders(int64_t now_epoch_s, int recent_window_sec) {
    MissedRemindersResult out{};
    const std::string day_key = SqliteStore::compute_day_bucket(now_epoch_s, 0);
    const std::string logical_day = day_bucket(now_epoch_s);
    const int64_t midnight = local_epoch_at(local_day_of(now_epoch_s), 0);

    for (const auto& t : store_.list_tasks()) {
        if (t.status == "parked_tomorrow") continue;
        if (task_completed_for_day(t, logical_day)) continue;
        // Starts earlier today; a legacy one-off instant from an earlier day is reported once
        std::vector<Occurrence> starts = occurrences_starting(t, midnight, now_epoch_s + 1, now_epoch_s);
        if (legacy_instant(t) && t.scheduled_epoch_s < midnight) {
            starts.push_back(*occurrence_for_day(t, now_epoch_s));
        }
        for (const auto& o : starts) {
            const std::string key = occurrence_key(t, o);
            if (store_.has_reminder_fired(key) || fired_clock_keys_.count(key) > 0) continue;

            store_.mark_reminder_fired(key, now_epoch_s);
            fired_clock_keys_.insert(key);
            if (is_session_task(t.id)) continue;

            const int64_t missed_sec = now_epoch_s - o.start_epoch_s;
            if (day_bucket(o.start_epoch_s) == logical_day && missed_sec <= recent_window_sec) {
                const TaskBlock run = as_occurrence(t, o);
                out.fire_now.push_back(make_reminder(SqliteStore::generate_id("rem"), run,
                                                     late_reason(run.start_time, missed_sec), now_epoch_s));
            } else {
                out.stale_carryover_titles.push_back(t.title);
            }
        }
    }

    for (const auto& h : store_.list_habits()) {
        if (!h.enabled || h.trigger_type != TriggerType::Clock) continue;
        const int64_t sched_s = today_epoch_for_hhmm(h.trigger_spec, now_epoch_s);
        if (sched_s <= 0 || sched_s > now_epoch_s) continue;
        const int64_t missed_sec = now_epoch_s - sched_s;
        if (missed_sec > recent_window_sec) continue;
        if (h.last_fired_epoch_s >= sched_s) continue;

        const std::string key = habit_fire_key(h, day_key);
        if (store_.has_reminder_fired(key) || fired_clock_keys_.count(key) > 0) continue;

        store_.mark_reminder_fired(key, now_epoch_s);
        fired_clock_keys_.insert(key);
        store_.mark_habit_fired(h.id, now_epoch_s);
        out.fire_now.push_back(make_reminder(SqliteStore::generate_id("rem"), h,
                                             late_reason(h.trigger_spec, missed_sec), now_epoch_s));
    }

    return out;
}

PowerResumeResult SchedulerEngine::handle_power_resume(int64_t real_sleep_sec, int64_t now_epoch_s) {
    PowerResumeResult res{};
    if (session_.active) {
        // Crossed the daily reset boundary OR slept > 15 minutes -> close stale session cleanly
        if (day_bucket(session_.started_epoch_s) != day_bucket(now_epoch_s) || real_sleep_sec >= 900) {
            stop_active(now_epoch_s, true);
            res.closed_stale_session = true;
        } else if (real_sleep_sec >= 30 && session_.running) {
            pause();
            res.paused_short_sleep = true;
        }
    }
    res.missed = collect_missed_reminders(now_epoch_s, 3600);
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
        out.push_back(make_reminder(SqliteStore::generate_id("rem"), h, trigger_type_label(trigger), now_epoch_s));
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
    return next_task_occurrence(task, now_epoch_s, reset_hour_local).start_epoch_s;
}

std::vector<ReminderEvent> SchedulerEngine::upcoming_clock_reminders(int64_t now_epoch_s) const {
    std::vector<ReminderEvent> out;

    for (const auto& t : store_.list_tasks()) {
        if (t.status == "parked_tomorrow") continue;
        if (!task_is_repeating(t) && t.completed) continue;
        // Skip starts already used up: fired, or begun early (then stopped or still running)
        Occurrence o = next_task_occurrence(t, now_epoch_s, reset_hour_);
        for (int hops = 0; o.start_epoch_s > now_epoch_s && occurrence_consumed(t, o); ++hops) {
            o = (hops < 8) ? next_task_occurrence(t, o.start_epoch_s, reset_hour_) : Occurrence{};
        }
        if (o.start_epoch_s <= now_epoch_s) continue;
        const TaskBlock run = as_occurrence(t, o);
        out.push_back(make_reminder("sched_task_" + t.id, run, "Scheduled " + run.start_time, o.start_epoch_s));
    }

    for (const auto& h : store_.list_habits()) {
        if (!h.enabled || h.trigger_type != TriggerType::Clock) continue;
        const int64_t fire_at = next_epoch_for_hhmm(h.trigger_spec, now_epoch_s);
        if (fire_at <= now_epoch_s) continue;
        out.push_back(make_reminder("sched_habit_" + h.id, h, h.trigger_spec, fire_at));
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
