#include "lucent/scheduler.hpp"
#include "lucent/gemini_client.hpp"
#include "lucent/pad_synth.hpp"
#include "lucent/text_util.hpp"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <type_traits>

namespace lucent {

namespace {

constexpr int kTinySeconds = 300;
constexpr int64_t kStaleGapSec = 900; // asleep or closed this long: the block is over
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

// tiny_action tells the step to do now. With every step ticked, the last one it told stays.
void follow_checklist(ActiveSession& s) {
    if (const int i = checklist::next_index(s.checklist, s.pickup); i >= 0) s.tiny_action = s.checklist[static_cast<size_t>(i)].text;
    else if (!s.pickup.empty() && std::none_of(s.checklist.begin(), s.checklist.end(), [&](const ChecklistItem& c) { return c.text == s.pickup; })) s.tiny_action = s.pickup;
}

ActiveSession session_for_task(const TaskBlock& t, bool tiny_5min, int64_t now_epoch_s) {
    ActiveSession s = fresh_session(tiny_5min, t.duration_minutes, now_epoch_s);
    s.task_id = t.id;
    s.source_kind = "block";
    s.title = tiny_5min ? (t.title + " (5 min)") : t.title;
    s.context_cluster = (!t.context_cluster.empty() && t.context_cluster != "general") ? t.context_cluster : t.title;
    s.description = t.description;
    s.tiny_action = t.tiny_action;
    s.checklist = checklist::fresh(checklist::steps_of(t.tiny_action, t.steps));
    follow_checklist(s);
    s.launch_target = t.launch_target;
    s.allowed = t.allowed;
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
    ev.tiny_action = src.tiny_action;
    if (ev.tiny_action.empty()) ev.tiny_action = kDefaultTinyAction;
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

// The session as flat JSON, without the fields that change every second.
std::string session_json(const ActiveSession& s) {
    std::string out = "{\"active\":true";
    const auto str = [&](const char* k, const std::string& v) {
        out += std::string(",\"") + k + "\":\"" + GeminiClient::json_escape(v) + "\"";
    };
    const auto num = [&](const char* k, auto v) { out += std::string(",\"") + k + "\":" + std::to_string(v); };
    const auto flag = [&](const char* k, bool v) { out += std::string(",\"") + k + "\":" + (v ? "true" : "false"); };
    flag("running", s.running);
    flag("tiny", s.tiny_mode);
    flag("extended", s.extended_from_tiny);
    flag("soft_ended", s.soft_ended);
    str("task_id", s.task_id);
    str("source", s.source_kind);
    str("anchor", s.habit_anchor);
    str("title", s.title);
    str("context", s.context_cluster);
    str("description", s.description);
    str("tiny_action", s.tiny_action);
    str("checklist", checklist::to_text(s.checklist));
    str("pickup", s.pickup);
    str("launch", s.launch_target);
    str("used_start", s.used_start);
    str("allow_exe", s.allowed.exe);
    str("allow_title", s.allowed.title);
    str("allow_url", s.allowed.url);
    str("allow_package", s.allowed.package);
    str("except_exe", s.allowed.not_exe);
    str("except_title", s.allowed.not_title);
    str("except_url", s.allowed.not_url);
    str("except_package", s.allowed.not_package);
    num("bucket", static_cast<int>(s.bucket));
    num("strict", static_cast<int>(s.strictness));
    num("total", s.total_seconds);
    num("started", s.started_epoch_s);
    num("pauses_used", s.pauses_used);
    num("paused_at", s.paused_at);
    num("pause_until", s.pause_until);
    num("pause_again_at", s.pause_again_at);
    str("pad_seed", s.pad.seed);
    num("pad_timbre", static_cast<int>(s.pad.timbre));
    num("pad_min_hz", s.pad.min_hz);
    num("pad_max_hz", s.pad.max_hz);
    num("pad_step", s.pad.step_sec);
    num("pad_notes", s.pad.note_count);
    num("pad_attack", s.pad.attack_sec);
    num("pad_release", s.pad.release_sec);
    num("pad_warmth", s.pad.warmth_hz);
    return out; // the caller adds the clock and closes it
}

ActiveSession session_from_json(const std::string& j) {
    ActiveSession s{};
    const auto str = [&](const char* k) { return text::json_string(j, k, true).value_or(std::string()); };
    const auto num = [&](const char* k, double fallback = 0.0) { return text::json_number(j, k, true).value_or(fallback); };
    const auto flag = [&](const char* k) { return text::json_bool(j, k, true).value_or(false); };
    s.active = flag("active");
    s.running = flag("running");
    s.tiny_mode = flag("tiny");
    s.extended_from_tiny = flag("extended");
    s.soft_ended = flag("soft_ended");
    s.task_id = str("task_id");
    s.source_kind = str("source");
    s.habit_anchor = str("anchor");
    s.title = str("title");
    s.context_cluster = str("context");
    s.description = str("description");
    s.tiny_action = str("tiny_action");
    s.checklist = checklist::from_text(str("checklist"));
    s.pickup = str("pickup");
    s.launch_target = str("launch");
    s.used_start = str("used_start");
    s.allowed = MatchRules{str("allow_exe"), str("allow_title"), str("allow_url"), str("allow_package"),
                           str("except_exe"), str("except_title"), str("except_url"), str("except_package")};
    s.bucket = static_cast<LifeBucket>(std::clamp(static_cast<int>(num("bucket")), 0, 3));
    s.strictness = static_cast<Strictness>(std::clamp(static_cast<int>(num("strict", 1)), 1, 4));
    s.total_seconds = static_cast<int>(num("total"));
    s.remaining_seconds = static_cast<int>(num("remaining"));
    s.elapsed_seconds = static_cast<int>(num("elapsed"));
    s.started_epoch_s = static_cast<int64_t>(num("started"));
    s.pauses_used = static_cast<int>(num("pauses_used"));
    s.paused_at = static_cast<int64_t>(num("paused_at"));
    s.pause_until = static_cast<int64_t>(num("pause_until"));
    s.pause_again_at = static_cast<int64_t>(num("pause_again_at"));
    const PadConfig d{};
    PadConfig p{};
    p.seed = str("pad_seed");
    p.timbre = static_cast<PadTimbre>(std::clamp(static_cast<int>(num("pad_timbre")), 0, 3));
    p.min_hz = static_cast<float>(num("pad_min_hz", d.min_hz));
    p.max_hz = static_cast<float>(num("pad_max_hz", d.max_hz));
    p.step_sec = static_cast<float>(num("pad_step", d.step_sec));
    p.note_count = static_cast<int>(num("pad_notes", d.note_count));
    p.attack_sec = static_cast<float>(num("pad_attack", d.attack_sec));
    p.release_sec = static_cast<float>(num("pad_release", d.release_sec));
    p.warmth_hz = static_cast<float>(num("pad_warmth", d.warmth_hz));
    s.pad = PadSynth::sanitized(p);
    return s;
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

void SchedulerEngine::save_session(int64_t now_epoch_s, bool force) {
    const std::string key = session_.active ? session_json(session_) : std::string();
    if (key == saved_session_key_ && (!force || key.empty())) return;
    std::string state;
    if (!key.empty()) {
        state = key + ",\"remaining\":" + std::to_string(session_.remaining_seconds) +
                ",\"elapsed\":" + std::to_string(session_.elapsed_seconds) +
                ",\"saved_at\":" + std::to_string(now_epoch_s) + "}";
    }
    if (store_.save_session_state(state)) saved_session_key_ = key;
}

bool SchedulerEngine::restore_session(int64_t now_epoch_s) {
    const std::string state = store_.load_session_state();
    session_ = state.empty() ? ActiveSession{} : session_from_json(state);
    saved_session_key_ = session_.active ? session_json(session_) : std::string();
    const auto task = session_.task_id.empty() ? std::nullopt : store_.get_task(session_.task_id);
    if (!session_.active || (task && !task->active)) { // nothing saved, or finished since
        store_.set_active_task("");
        session_ = ActiveSession{};
        save_session(now_epoch_s);
        return false;
    }
    const auto saved_at = static_cast<int64_t>(text::json_number(state, "saved_at", true).value_or(0.0));
    if (now_epoch_s - saved_at >= kStaleGapSec || day_bucket(session_.started_epoch_s) != day_bucket(now_epoch_s)) {
        stop_active(std::min(saved_at, now_epoch_s), /*log_partial=*/true);
        save_session(now_epoch_s);
        return false;
    }
    return true;
}

bool SchedulerEngine::is_session_task(const std::string& task_id) const noexcept {
    return session_.active && !task_id.empty() && session_.task_id == task_id;
}

bool SchedulerEngine::start_task(const std::string& task_id, bool tiny_5min, int64_t now_epoch_s) {
    if (is_session_task(task_id)) return true;
    const auto task_opt = store_.get_task(task_id);
    if (!task_opt.has_value() || session_is_strict(session_)) return false;
    stop_active(now_epoch_s, /*log_partial=*/true);
    const auto occ = occurrence_for_day(*task_opt, now_epoch_s);
    std::string used_start;
    if (occ.has_value()) {
        const std::string key = occurrence_key(*task_opt, *occ);
        if (!occurrence_consumed(*task_opt, *occ)) used_start = key;
        store_.mark_reminder_fired(key, now_epoch_s);
        fired_clock_keys_.insert(key);
    }
    store_.set_active_task(task_opt->id, tiny_5min);
    // A day changed on its own runs for its own length
    session_ = session_for_task(occ.has_value() ? as_occurrence(*task_opt, *occ) : *task_opt, tiny_5min, now_epoch_s);
    session_.used_start = used_start;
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

bool SchedulerEngine::start_ad_hoc(
    const std::string& title, const std::string& tiny_action,
    const std::string& launch_target, LifeBucket bucket,
    Strictness strictness, int duration_minutes,
    const PadConfig& pad, bool tiny_5min, int64_t now_epoch_s,
    const std::string& source_kind, const std::string& habit_anchor, const std::string& more_steps) {
    if (session_is_strict(session_)) return false;
    stop_active(now_epoch_s, /*log_partial=*/true);
    store_.set_active_task(""); // An ad-hoc session replaces any active task block
    session_ = fresh_session(tiny_5min, duration_minutes, now_epoch_s);
    session_.source_kind = source_kind.empty() ? "ad_hoc" : source_kind;
    session_.habit_anchor = habit_anchor;
    session_.title = title;
    session_.context_cluster = title;
    session_.tiny_action = tiny_action;
    session_.checklist = checklist::fresh(checklist::steps_of(tiny_action, more_steps));
    session_.launch_target = launch_target;
    session_.bucket = bucket;
    session_.strictness = strictness;
    session_.pad = PadSynth::sanitized(pad);
    if (source_kind == "shelf") session_.pad.seed = PadSynth::random_seed(); // it has no sound of its own yet
    return true;
}

bool SchedulerEngine::pause() noexcept {
    if (session_is_locked(session_)) return false;
    session_.running = false;
    return true;
}

bool SchedulerEngine::pause_for(int minutes, int64_t now_epoch_s) noexcept {
    if (!pause_state(session_, now_epoch_s).can) return false;
    session_.running = false;
    ++session_.pauses_used;
    session_.paused_at = now_epoch_s;
    session_.pause_until = now_epoch_s + std::clamp(minutes, 1, kMaxPauseMinutes) * 60;
    return true;
}

void SchedulerEngine::end_pause(int64_t now_epoch_s) noexcept {
    if (session_.paused_at > 0) {
        const int64_t now_s = now_epoch_s > 0 ? now_epoch_s : static_cast<int64_t>(std::time(nullptr));
        session_.pause_again_at = now_s + std::max<int64_t>(0, now_s - session_.paused_at);
    }
    session_.paused_at = session_.pause_until = 0;
}

void SchedulerEngine::resume(int64_t now_epoch_s) noexcept {
    if (session_.active && !session_.soft_ended) {
        end_pause(now_epoch_s);
        session_.running = true;
    }
}

void SchedulerEngine::shorten_to(int secs, int64_t now_epoch_s) noexcept {
    if (!session_.active || session_is_locked(session_)) return;
    end_pause(now_epoch_s);
    session_.remaining_seconds = session_.total_seconds = std::max(60, secs);
    session_.soft_ended = false;
    session_.running = true;
}

std::string pause_label(const PauseState& p) {
    if (p.left <= 0) return "No Pauses Left";
    if (p.wait_sec > 0) return "Pause in " + std::to_string((p.wait_sec + 59) / 60) + " min";
    return "Pause (" + std::to_string(p.left) + " left)";
}

std::string pause_problem(const ActiveSession& s, int64_t now_epoch_s) {
    if (session_is_locked(s)) return "A Lockdown block cannot be paused.";
    const PauseState p = pause_state(s, now_epoch_s);
    if (p.can || !s.active || !s.running) return {};
    if (p.left <= 0) return "This block has no pauses left.";
    return "You can pause again in " + std::to_string((p.wait_sec + 59) / 60) + " min.";
}

void SchedulerEngine::extend_minutes(int minutes) noexcept {
    if (!session_.active || minutes <= 0) return;
    if (session_.tiny_mode) {
        session_.extended_from_tiny = true;
    }
    end_pause(0);
    const int add_sec = minutes * 60;
    session_.remaining_seconds += add_sec;
    session_.total_seconds += add_sec;
    session_.soft_ended = false;
    session_.running = true;
}

void SchedulerEngine::note_next_step(const std::string& step) {
    if (!session_.active || step.empty()) return;
    session_.pickup = step;
    follow_checklist(session_);
}

void SchedulerEngine::toggle_step(size_t index) {
    if (!session_.active || index >= session_.checklist.size()) return;
    auto& items = session_.checklist;
    items[index].done = !items[index].done;
    // Words of the user's own are followed until the list is used again
    if (std::none_of(items.begin(), items.end(), [&](const ChecklistItem& c) { return c.text == session_.pickup; })) session_.pickup.clear();
    follow_checklist(session_);
}

void SchedulerEngine::add_step(const std::string& text_in) {
    const std::string step = text::trim_ascii(text_in);
    if (!session_.active || step.empty() || session_.checklist.size() >= checklist::kMaxSteps) return;
    session_.checklist.push_back({step, false, true});
    follow_checklist(session_);
}

void SchedulerEngine::refresh_steps(const TaskBlock& t) {
    if (!is_session_task(t.id)) return;
    session_.checklist = checklist::merged(checklist::steps_of(t.tiny_action, t.steps), session_.checklist);
    session_.tiny_action = t.tiny_action;
    follow_checklist(session_);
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

bool SchedulerEngine::complete_active(int64_t now_epoch_s) {
    if (session_is_locked(session_)) return false;
    if (session_.active) {
        const int64_t ended_s = (now_epoch_s > 0) ? now_epoch_s : static_cast<int64_t>(std::time(nullptr));
        if (!session_.task_id.empty()) store_.mark_task_completed_for_day(session_.task_id, day_bucket(ended_s));
        const SessionLog log = log_active_session(ended_s, session_.elapsed_seconds, /*completed=*/true);
        if (log.source_kind == "habit") {
            store_.add_milestone_event(MilestoneEvent{
                0, log.day_bucket, ended_s, "habit_done", log.title, session_.habit_anchor
            });
        }
    }
    end_session();
    return true;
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

bool SchedulerEngine::cancel_active(int64_t now_epoch_s) {
    if (!session_can_cancel(session_)) return false;
    if (!session_.used_start.empty()) {
        const auto t = store_.get_task(session_.task_id);
        const auto occ = t ? occurrence_for_day(*t, now_epoch_s) : std::nullopt;
        // One that has passed stays used, or it would be reported as missed
        if (occ && occ->start_epoch_s > now_epoch_s && occurrence_key(*t, *occ) == session_.used_start) {
            store_.unmark_reminder_fired(session_.used_start);
            fired_clock_keys_.erase(session_.used_start);
        }
    }
    stop_active(now_epoch_s, /*log_partial=*/true);
    return true;
}

SchedulerTickResult SchedulerEngine::fast_forward_seconds(int seconds, int64_t now_epoch_s) {
    if (seconds <= 0) return {};
    return tick(seconds, now_epoch_s);
}

SchedulerTickResult SchedulerEngine::tick(int dt_sec, int64_t now_epoch_s) {
    SchedulerTickResult res{};
    if (session_.pause_until > 0 && now_epoch_s >= session_.pause_until) session_.pause_until = 0; // blocking is back
    if (dt_sec > 0 && session_.active && session_.running && !session_.soft_ended) {
        // One step may be longer than what was left (Android catches up after sleep)
        session_.elapsed_seconds += std::min(dt_sec, session_.remaining_seconds);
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
    const int now_min = now_tm.tm_hour * 60 + now_tm.tm_min;
    const std::string day_key = SqliteStore::compute_day_bucket(now_epoch_s, 0);
    const std::string logical_day = day_bucket(now_epoch_s);

    for (const auto& t : store_.list_tasks()) {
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

    const auto habits = store_.list_habits();
    for (const auto& [id, at] : store_.take_delayed_habits(now_epoch_s)) {
        if (now_epoch_s - at > 3600) continue; // Lucent was closed or asleep: too old to ask now
        for (const auto& h : habits) {
            if (h.id != id || !h.enabled) continue;
            const std::string reason = h.trigger_type == TriggerType::Clock ? h.trigger_spec : trigger_type_label(h.trigger_type);
            res.fired_reminders.push_back(make_reminder(SqliteStore::generate_id("rem"), h, reason, now_epoch_s));
        }
    }

    for (const auto& h : habits) {
        if (!h.enabled || h.trigger_type != TriggerType::Clock) continue;
        if (minute_of_day(h.trigger_spec) != now_min) continue;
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
                if (day_bucket(o.start_epoch_s) == logical_day) {
                    const TaskBlock run = as_occurrence(t, o);
                    out.stale.push_back(make_reminder(SqliteStore::generate_id("rem"), run, "Missed at " + run.start_time, o.start_epoch_s));
                }
            }
        }
    }

    for (const auto& h : store_.list_habits()) {
        if (!h.enabled || h.trigger_type != TriggerType::Clock) continue;
        const int64_t sched_s = today_epoch_for_hhmm(h.trigger_spec, now_epoch_s);
        if (sched_s <= 0 || sched_s > now_epoch_s) continue;
        const int64_t missed_sec = now_epoch_s - sched_s;
        if (h.last_fired_epoch_s >= sched_s) continue;
        if (missed_sec > recent_window_sec) {
            const std::string late = habit_fire_key(h, day_key);
            if (day_bucket(sched_s) != logical_day || store_.has_reminder_fired(late)) continue;
            store_.mark_reminder_fired(late, now_epoch_s);
            fired_clock_keys_.insert(late);
            out.stale.push_back(make_reminder(SqliteStore::generate_id("rem"), h, "Missed at " + h.trigger_spec, sched_s));
            continue;
        }

        const std::string key = habit_fire_key(h, day_key);
        if (store_.has_reminder_fired(key) || fired_clock_keys_.count(key) > 0) continue;

        store_.mark_reminder_fired(key, now_epoch_s);
        fired_clock_keys_.insert(key);
        store_.mark_habit_fired(h.id, now_epoch_s);
        out.fire_now.push_back(make_reminder(SqliteStore::generate_id("rem"), h,
                                             late_reason(h.trigger_spec, missed_sec), now_epoch_s));
    }

    std::stable_sort(out.stale.begin(), out.stale.end(), [](const ReminderEvent& a, const ReminderEvent& b) { return a.fire_epoch_s < b.fire_epoch_s; });
    return out;
}

PowerResumeResult SchedulerEngine::handle_power_resume(int64_t real_sleep_sec, int64_t now_epoch_s) {
    PowerResumeResult res{};
    if (session_.active) {
        // Crossed the daily reset boundary OR slept > 15 minutes -> close stale session cleanly
        if (day_bucket(session_.started_epoch_s) != day_bucket(now_epoch_s) || real_sleep_sec >= kStaleGapSec) {
            stop_active(now_epoch_s, true);
            res.closed_stale_session = true;
        } else if (real_sleep_sec >= 30 && session_.running) {
            res.paused_short_sleep = pause();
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

std::vector<ReminderEvent> SchedulerEngine::complete_block(int64_t now_epoch_s) {
    // Finishing an After Block habit is not a focus block: it would set itself off again
    const bool chains = session_.active && session_.source_kind != "habit";
    if (!complete_active(now_epoch_s) || !chains) return {};
    return fire_anchor_event(TriggerType::AfterBlock, now_epoch_s, /*ignore_cooldown=*/true);
}

std::vector<Occurrence> SchedulerEngine::unfinished_today(const TaskBlock& t, int64_t now_epoch_s) const {
    int64_t logical = 0;
    const std::string bucket = day_bucket(now_epoch_s);
    if (t.bucket != LifeBucket::Work || task_completed_for_day(t, bucket) || !parse_day_key(bucket, logical)) return {};
    return occurrences_starting(t, local_epoch_at(logical, reset_hour_ * 60), local_epoch_at(logical + 1, reset_hour_ * 60), now_epoch_s);
}

int SchedulerEngine::count_unfinished_work(int64_t now_epoch_s) const {
    int n = 0;
    for (const auto& t : store_.list_tasks()) {
        n += task_is_repeating(t) || task_first_day(t) == kNoDay || unfinished_today(t, now_epoch_s).empty() ? 0 : 1;
    }
    return n;
}

int SchedulerEngine::park_work(int64_t now_epoch_s) {
    int n = 0;
    for (auto& t : store_.list_tasks()) {
        if (task_is_repeating(t) || task_first_day(t) == kNoDay) continue; // comes round by itself
        const auto left = unfinished_today(t, now_epoch_s);
        if (left.empty()) continue;
        ++n;
        t.start_date = day_key(left.back().day + 1);
        t.start_time = hhmm_of(left.back().start_min);
        t.end_time = compute_end_hhmm(t.start_time, t.duration_minutes);
        t.scheduled_epoch_s = 0;
        store_.upsert_task(t);
    }
    return n;
}

bool SchedulerEngine::parse_hhmm(const std::string& hhmm, int& out_hour, int& out_min) {
    const int at = minute_of_day(hhmm);
    if (at < 0) return false;
    out_hour = at / 60;
    out_min = at % 60;
    return true;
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
        const bool is_fun_or_hobby = s.bucket != LifeBucket::Work;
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
