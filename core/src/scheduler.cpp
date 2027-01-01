#include "lucent/scheduler.hpp"
#include "lucent/gemini_client.hpp"
#include "lucent/pad_synth.hpp"
#include "lucent/rule_match.hpp"
#include "lucent/text_util.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <random>
#include <sstream>
#include <type_traits>

namespace lucent {

namespace {

constexpr int kTinySeconds = 300;
constexpr int64_t kLateSec = 3600; // reminders due longer ago share one card instead of ringing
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
    str("allow_all", rule_match::all_to_text(s.allowed.all));
    num("bucket", static_cast<int>(s.bucket));
    num("strict", static_cast<int>(s.strictness));
    num("total", s.total_seconds);
    num("started", s.started_epoch_s);
    num("ended", s.ended_epoch_s);
    num("pauses_used", s.pauses_used);
    str("pad_seed", s.pad.seed);
    num("pad_timbre", static_cast<int>(s.pad.timbre));
    num("pad_min_hz", s.pad.min_hz);
    num("pad_max_hz", s.pad.max_hz);
    num("pad_step", s.pad.step_sec);
    num("pad_notes", s.pad.note_count);
    num("pad_attack", s.pad.attack_sec);
    num("pad_release", s.pad.release_sec);
    num("pad_warmth", s.pad.warmth_hz);
    return out; // clock_json() goes on with it
}

// What changes every second, and the end of the object without its closing brace.
std::string clock_json(const ActiveSession& s) {
    return ",\"remaining\":" + std::to_string(s.remaining_seconds) + ",\"elapsed\":" + std::to_string(s.elapsed_seconds) +
           ",\"paused_sec\":" + std::to_string(s.paused_sec) + ",\"pause_left\":" + std::to_string(s.pause_left_sec) +
           ",\"pause_wait\":" + std::to_string(s.pause_wait_sec);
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
                           str("except_exe"), str("except_title"), str("except_url"), str("except_package"),
                           rule_match::all_from_text(str("allow_all"))};
    s.bucket = static_cast<LifeBucket>(std::clamp(static_cast<int>(num("bucket")), 0, 3));
    s.strictness = static_cast<Strictness>(std::clamp(static_cast<int>(num("strict", 1)), 1, 4));
    s.total_seconds = static_cast<int>(num("total"));
    s.remaining_seconds = static_cast<int>(num("remaining"));
    s.elapsed_seconds = static_cast<int>(num("elapsed"));
    s.started_epoch_s = static_cast<int64_t>(num("started"));
    s.pauses_used = static_cast<int>(num("pauses_used"));
    s.ended_epoch_s = static_cast<int64_t>(num("ended"));
    s.paused_sec = static_cast<int>(num("paused_sec"));
    s.pause_left_sec = static_cast<int>(num("pause_left"));
    s.pause_wait_sec = static_cast<int>(num("pause_wait"));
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

std::string habit_reason(const HabitTrigger& h) {
    return h.trigger_type == TriggerType::Clock ? h.trigger_spec : trigger_type_label(h.trigger_type);
}

// The pause it is in, and the wait for the next one, as `dt` seconds pass.
void advance_pause(ActiveSession& s, int dt) noexcept {
    if (!s.active || dt <= 0) return;
    if (!s.running && !s.soft_ended) s.paused_sec += dt;
    if (s.pause_left_sec < kOpenPauseSec) s.pause_left_sec = std::max(0, s.pause_left_sec - dt); // at 0 blocking is back
    s.pause_wait_sec = std::max(0, s.pause_wait_sec - dt);
}

} // namespace

std::string missed_when(int64_t at_epoch_s, int64_t now_epoch_s, bool inside) {
    const int64_t day = local_day_of(at_epoch_s), today = local_day_of(now_epoch_s);
    const std::tm at = to_local_tm(at_epoch_s);
    return (day == today ? std::string(inside ? "today" : "Today") : day == today - 1 ? std::string(inside ? "yesterday" : "Yesterday") : short_date(day, today)) +
           " at " + hhmm_of(at.tm_hour * 60 + at.tm_min);
}

std::string reminder_when(const ReminderEvent& ev, int64_t now_epoch_s) {
    const int64_t late = now_epoch_s - ev.fire_epoch_s;
    if (ev.fire_epoch_s <= 0 || late < 60) return ev.trigger_reason;
    if (late <= kLateSec) return "Missed " + std::to_string(late / 60) + " min ago (" + ev.trigger_reason + ")";
    return "Missed " + missed_when(ev.fire_epoch_s, now_epoch_s, /*inside=*/true);
}

void add_once(std::vector<ReminderEvent>& list, ReminderEvent ev) {
    std::erase_if(list, [&](const ReminderEvent& r) { return same_source(r, ev); });
    list.push_back(std::move(ev));
}

std::string reminders_to_text(const std::vector<ReminderEvent>& list) {
    std::string out;
    for (const auto& e : list) {
        if (e.source_id.empty()) continue;
        out += (e.is_habit ? "h\t" : "t\t") + e.source_id + "\t" + std::to_string(e.fire_epoch_s) + "\t" +
               std::to_string(e.duration_minutes) + "\t" + e.trigger_reason + "\n";
    }
    return out;
}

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

std::string SchedulerEngine::session_key() const {
    if (!session_.active) return {};
    return session_json(session_) + (held_ ? session_json(*held_) : std::string());
}

void SchedulerEngine::save_session(int64_t now_epoch_s, bool force) {
    const std::string key = session_key();
    if (key == saved_session_key_ && (!force || key.empty())) return;
    std::string state;
    if (!key.empty()) {
        state = session_json(session_) + clock_json(session_);
        if (held_) state += ",\"held\":" + session_json(*held_) + clock_json(*held_) + "}";
        state += ",\"saved_at\":" + std::to_string(now_epoch_s) + "}";
    }
    if (store_.save_session_state(state)) saved_session_key_ = key;
}

bool SchedulerEngine::restore_session(int64_t now_epoch_s) {
    const std::string state = store_.load_session_state();
    session_ = state.empty() ? ActiveSession{} : session_from_json(state);
    held_.reset();
    if (const auto on_hold = state.empty() ? std::nullopt : text::json_object(state, "held")) held_ = session_from_json(*on_hold);
    saved_session_key_ = session_key();
    const auto over = [&](const ActiveSession& s) { // finished since
        const auto task = s.task_id.empty() ? std::nullopt : store_.get_task(s.task_id);
        return !s.active || (task && !task->active);
    };
    if (held_ && over(*held_)) held_.reset();
    if (over(session_)) end_session();
    if (!session_.active) {
        store_.set_active_task("");
        session_ = ActiveSession{};
        save_session(now_epoch_s);
        return false;
    }
    const auto saved_at = static_cast<int64_t>(text::json_number(state, "saved_at", true).value_or(0.0));
    const int64_t gap = saved_at > 0 ? std::clamp<int64_t>(now_epoch_s - saved_at, 0, 10LL * 365 * 86400) : 0;
    if (gap > 0) advance_session(static_cast<int>(gap), now_epoch_s, /*awake_sec=*/0);
    return true;
}

bool SchedulerEngine::is_session_task(const std::string& task_id) const noexcept {
    return session_.active && !task_id.empty() && (session_.task_id == task_id || (held_ && held_->task_id == task_id));
}

bool SchedulerEngine::start_task(const std::string& task_id, bool tiny_5min, int64_t now_epoch_s, bool over_strict) {
    if (held_ && !task_id.empty() && held_->task_id == task_id) { // the block goes on instead of the habit
        stop_active(now_epoch_s, /*log_partial=*/true);
        return true;
    }
    if (is_session_task(task_id)) return true;
    const auto task_opt = store_.get_task(task_id);
    if (!task_opt.has_value() || (!over_strict && session_is_strict(guarded()))) return false;
    stop_all(now_epoch_s, /*log_partial=*/true);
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

std::optional<TaskBlock> SchedulerEngine::delay_task(const std::string& task_id, int minutes, int64_t now_epoch_s) {
    store_.increment_task_snooze(task_id, day_bucket(now_epoch_s));
    auto t = store_.get_task(task_id);
    if (!t) return std::nullopt;
    const int64_t at = now_epoch_s + minutes * 60, at_day = local_day_of(at);
    const std::string at_hhmm = hhmm_of(static_cast<int>((at - local_epoch_at(at_day, 0)) / 60));
    if (task_is_repeating(*t)) {
        // The start that reminded is the last one that has passed, maybe yesterday's; one later today keeps its time
        const auto passed = occurrences_starting(*t, now_epoch_s - 86400, now_epoch_s + 1, now_epoch_s);
        const auto occ = !passed.empty() ? std::optional<Occurrence>(passed.back()) : occurrence_for_day(*t, now_epoch_s);
        if (!occ) return t;
        const std::string series = day_key(occ->series_day);
        std::erase_if(t->exceptions, [&](const TaskException& x) { return x.series_day == series; });
        t->exceptions.push_back({series, false, day_key(at_day), at_hhmm, occ->duration_min});
    } else {
        t->start_date = day_key(at_day);
        t->start_time = at_hhmm;
        t->end_time = compute_end_hhmm(at_hhmm, t->duration_minutes);
        t->scheduled_epoch_s = 0;
    }
    store_.upsert_task(*t);
    return t;
}

std::string SchedulerEngine::blocks_digest(int64_t now_epoch_s) const {
    const std::string bucket = day_bucket(now_epoch_s);
    const int64_t today = local_day_of(now_epoch_s);
    std::vector<std::pair<int64_t, std::string>> rows;
    std::string rest;
    for (const auto& t : store_.list_tasks()) {
        auto occ = occurrence_for_day(t, now_epoch_s);
        if (occ && day_bucket(occ->start_epoch_s) != bucket) occ.reset();
        const std::string mark = is_session_task(t.id) ? "*" : task_completed_for_day(t, bucket) ? "x" : " ";
        const std::string what = "[" + mark + "] " + t.title + " (" + bucket_label(t.bucket) + ", " + strictness_label(t.strictness);
        const int64_t first = task_first_day(t);
        if (occ) rows.emplace_back(occ->start_epoch_s, "- Today " + hhmm_of(occ->start_min) + " " + what + ")\n");
        else rest += "- " + t.start_time + " " + what + ", " + (task_is_repeating(t) ? repeat_rule_label(t.repeat, first == kNoDay ? today : first, today)
                                                                : first == kNoDay ? std::string("Once") : short_date(first, today)) + ")\n";
    }
    std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::string out;
    for (const auto& r : rows) out += r.second;
    return out + rest;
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
    if (source_kind == "habit" && session_.active) {
        if (session_.source_kind == "habit") stop_active(now_epoch_s, /*log_partial=*/true); // one habit after another
        if (session_.active && !session_.soft_ended) held_ = std::move(session_);
        else stop_active(now_epoch_s, /*log_partial=*/true);
    } else {
        if (session_is_strict(guarded())) return false;
        stop_all(now_epoch_s, /*log_partial=*/true);
        store_.set_active_task(""); // An ad-hoc session replaces any active task block
    }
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

bool SchedulerEngine::pause_for(int minutes) noexcept {
    if (!pause_state(session_).can) return false;
    session_.running = false;
    session_.paused_sec = 0;
    if (session_is_gentle(session_)) {
        session_.pause_left_sec = minutes > 0 ? std::min(minutes, 24 * 60) * 60 : kOpenPauseSec;
        return true;
    }
    ++session_.pauses_used;
    session_.pause_left_sec = std::clamp(minutes, 1, kMaxPauseMinutes) * 60;
    return true;
}

void SchedulerEngine::end_pause() noexcept {
    if (session_.paused_sec > 0 && !session_is_gentle(session_)) session_.pause_wait_sec = session_.paused_sec;
    session_.paused_sec = session_.pause_left_sec = 0;
}

void SchedulerEngine::resume() noexcept {
    if (session_.active && !session_.soft_ended) {
        end_pause();
        session_.running = true;
    }
}

void SchedulerEngine::shorten_to(int secs) noexcept {
    if (!session_.active || session_is_locked(session_)) return;
    end_pause();
    session_.remaining_seconds = session_.total_seconds = std::max(60, secs);
    session_.soft_ended = false;
    session_.ended_epoch_s = 0;
    session_.running = true;
}

std::string pause_label(const PauseState& p) {
    if (!p.limited) return "Pause";
    if (p.left <= 0) return "No Pauses Left";
    if (p.wait_sec > 0) return "Pause in " + std::to_string((p.wait_sec + 59) / 60) + " min";
    return "Pause (" + std::to_string(p.left) + " left)";
}

std::string pause_problem(const ActiveSession& s) {
    if (session_is_locked(s)) return "A Lockdown block cannot be paused.";
    const PauseState p = pause_state(s);
    if (p.can || !s.active || !s.running) return {};
    if (p.left <= 0) return "This block has no pauses left.";
    return "You can pause again in " + std::to_string((p.wait_sec + 59) / 60) + " min.";
}

void SchedulerEngine::extend_minutes(int minutes) noexcept {
    if (!session_.active || minutes <= 0) return;
    if (session_.tiny_mode) {
        session_.extended_from_tiny = true;
    }
    end_pause();
    const int add_sec = minutes * 60;
    session_.remaining_seconds += add_sec;
    session_.total_seconds += add_sec;
    session_.soft_ended = false;
    session_.ended_epoch_s = 0;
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
    ActiveSession& s = guarded(); // the block itself, on hold or not
    s.checklist = checklist::merged(checklist::steps_of(t.tiny_action, t.steps), s.checklist);
    s.tiny_action = t.tiny_action;
    follow_checklist(s);
}

SessionLog SchedulerEngine::log_active_session(int64_t ended_s, int64_t dur_s, bool completed) {
    SessionLog log{};
    if (session_.soft_ended && session_.ended_epoch_s > 0) ended_s = std::min(ended_s, session_.ended_epoch_s); // answered later
    log.started_epoch_s = (session_.started_epoch_s > 0) ? std::min(session_.started_epoch_s, ended_s) : (ended_s - dur_s);
    log.day_bucket = day_bucket(log.started_epoch_s); // the day it began, its tick and its minutes alike
    log.ended_epoch_s = ended_s;
    log.duration_sec = dur_s;
    log.title = session_.title.empty() ? "Focus Session" : session_.title;
    log.bucket = session_.bucket;
    log.strictness = session_.strictness;
    log.tiny_mode = session_.tiny_mode;
    log.completed = completed;
    log.source_kind = session_.source_kind.empty() ? "block" : session_.source_kind;
    log.extended_from_tiny = session_.extended_from_tiny || (session_.tiny_mode && dur_s >= 360);
    log.task_id = session_.task_id;
    log.id = store_.add_session_log(log);
    return log;
}

void SchedulerEngine::end_session() noexcept {
    if (held_) {
        session_ = std::move(*held_);
        held_.reset();
        return;
    }
    session_.active = false;
    session_.running = false;
    session_.soft_ended = false;
    session_.extended_from_tiny = false;
}

bool SchedulerEngine::complete_active(int64_t now_epoch_s) {
    if (session_is_locked(session_)) return false;
    done_.reset();
    if (session_.active) {
        const int64_t ended_s = (now_epoch_s > 0) ? now_epoch_s : static_cast<int64_t>(std::time(nullptr));
        // Done for the day it was started on: one finished just after the daily reset leaves the new day's block to do
        const SessionLog log = log_active_session(ended_s, session_.elapsed_seconds, /*completed=*/true);
        if (!session_.task_id.empty()) store_.mark_task_completed_for_day(session_.task_id, log.day_bucket);
        if (log.source_kind == "habit") {
            store_.add_milestone_event(MilestoneEvent{
                0, log.day_bucket, ended_s, "habit_done", log.title, session_.habit_anchor
            });
        } else {
            done_ = Completed{session_, log};
        }
    }
    end_session();
    return true;
}

bool SchedulerEngine::undo_complete(int64_t now_epoch_s) {
    if (!done_) return false;
    Completed last = std::move(*done_);
    done_.reset();
    const std::string& id = last.session.task_id;
    const bool stands_alone = id.empty();
    if (session_.active) {
        if (!stands_alone) return mark_not_done(id, last.log.day_bucket, now_epoch_s).has_value();
        store_.delete_session_log(last.log.id);
        last.log.completed = false;
        if (last.log.duration_sec >= kPartialSessionSec) store_.add_session_log(last.log);
        return true;
    }
    if (!stands_alone && !store_.unmark_task_completed_for_day(id, last.log.day_bucket)) return false; // deleted since
    store_.delete_session_log(last.log.id); // it is logged when it ends
    if (!stands_alone) store_.set_active_task(id, last.session.tiny_mode);
    session_ = std::move(last.session);
    return true;
}

std::string SchedulerEngine::give_back_start(const TaskBlock& t, int64_t now_epoch_s, const std::string& only) {
    const auto occ = occurrence_for_day(t, now_epoch_s);
    // One that has passed stays used, or it would be reported as missed
    if (!occ || occ->start_epoch_s <= now_epoch_s) return {};
    const std::string key = occurrence_key(t, *occ);
    if (!only.empty() && key != only) return {};
    store_.unmark_reminder_fired(key);
    fired_clock_keys_.erase(key);
    return key;
}

std::optional<DoneMark> SchedulerEngine::mark_not_done(const std::string& task_id, const std::string& day, int64_t now_epoch_s) {
    const auto t = store_.get_task(task_id);
    if (!t) return std::nullopt;
    DoneMark m{};
    m.task_id = task_id;
    // A one-off block is done once, maybe on another day than its own
    m.day = task_is_repeating(*t) || t->last_completed_day.empty() ? day : t->last_completed_day;
    if (!store_.unmark_task_completed_for_day(task_id, m.day, &m.logs)) return std::nullopt;
    if (m.day == day_bucket(now_epoch_s) && !is_session_task(task_id)) m.start = give_back_start(*t, now_epoch_s);
    return m;
}

bool SchedulerEngine::mark_done_again(const DoneMark& mark, int64_t now_epoch_s) {
    const bool runs = is_session_task(mark.task_id);
    if (runs && mark.day == day_bucket(now_epoch_s)) return false;
    store_.mark_task_completed_for_day(mark.task_id, mark.day);
    if (runs) store_.set_active_task(mark.task_id, guarded().tiny_mode);
    for (const auto& l : mark.logs) store_.add_session_log(l);
    if (!mark.start.empty()) {
        store_.mark_reminder_fired(mark.start, now_epoch_s);
        fired_clock_keys_.insert(mark.start);
    }
    return true;
}

void SchedulerEngine::stop_active(int64_t now_epoch_s, bool log_partial) {
    // Credit real partial focus effort (>= 3 min) so early stops or Park & Close never erase progress
    if (log_partial && session_.active && session_.elapsed_seconds >= kPartialSessionSec) {
        const int64_t ended_s = (now_epoch_s > 0) ? now_epoch_s : static_cast<int64_t>(std::time(nullptr));
        log_active_session(ended_s, static_cast<int64_t>(session_.elapsed_seconds), /*completed=*/false);
    }
    if (session_.active) done_.reset(); // this one is the last block now
    // Otherwise the stopped block would be restored as active on the next launch
    if (session_.active && !session_.task_id.empty()) {
        store_.set_active_task("");
    }
    end_session();
}

void SchedulerEngine::stop_all(int64_t now_epoch_s, bool log_partial) {
    stop_active(now_epoch_s, log_partial);
    stop_active(now_epoch_s, log_partial); // the one that was on hold
}

bool SchedulerEngine::cancel_active(int64_t now_epoch_s) {
    if (!session_can_cancel(session_)) return false;
    if (!session_.used_start.empty()) {
        if (const auto t = store_.get_task(session_.task_id)) give_back_start(*t, now_epoch_s, session_.used_start);
    }
    stop_active(now_epoch_s, /*log_partial=*/true);
    return true;
}

SchedulerTickResult SchedulerEngine::fast_forward_seconds(int seconds, int64_t now_epoch_s) {
    if (seconds <= 0) return {};
    return tick(seconds, now_epoch_s);
}

bool SchedulerEngine::advance_session(int dt_sec, int64_t now_epoch_s, int awake_sec) noexcept {
    advance_pause(session_, dt_sec);
    if (held_) advance_pause(*held_, dt_sec);
    if (dt_sec <= 0 || !session_.active || !session_.running || session_.soft_ended) return false;
    // One step may be longer than what was left (after sleep)
    const int ran = std::min(dt_sec, session_.remaining_seconds);
    session_.elapsed_seconds += awake_sec < 0 ? ran : std::min(ran, awake_sec);
    session_.remaining_seconds -= ran;
    if (session_.remaining_seconds > 0) return false;
    session_.remaining_seconds = 0;
    session_.running = false;
    session_.soft_ended = true;
    session_.ended_epoch_s = now_epoch_s - (dt_sec - ran);
    return true;
}

SchedulerTickResult SchedulerEngine::tick(int dt_sec, int64_t now_epoch_s, int awake_sec) {
    SchedulerTickResult res{};
    res.soft_block_ended = advance_session(dt_sec, now_epoch_s, awake_sec);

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
        for (const auto& h : habits) {
            if (h.id != id || !h.enabled) continue;
            const bool late = now_epoch_s - at > kLateSec;
            (late ? res.missed : res.fired_reminders).push_back(make_reminder(SqliteStore::generate_id("rem"), h, habit_reason(h), late ? at : now_epoch_s));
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

MissedRemindersResult SchedulerEngine::collect_missed_reminders(int64_t now_epoch_s, int64_t since_epoch_s, int recent_window_sec) {
    MissedRemindersResult out{};
    int64_t logical = 0;
    if (!parse_day_key(day_bucket(now_epoch_s), logical)) return out;
    const int64_t day_start = local_epoch_at(logical, reset_hour_ * 60);
    const int64_t from = since_epoch_s > 0 ? std::clamp(since_epoch_s, local_epoch_at(logical - kMissedDaysBack, reset_hour_ * 60), day_start) : day_start;
    const std::string today = day_bucket(now_epoch_s);
    const auto done = from < day_start ? store_.list_task_completions(day_bucket(from), today) : std::unordered_set<std::string>{};
    const auto off = [&](const std::string& day) { return day != today && store_.is_day_off(day); };
    // Of several misses of one block or habit only the last is told
    const auto tell = [&](std::optional<ReminderEvent> last, int64_t at) {
        if (!last) return;
        (now_epoch_s - at <= recent_window_sec ? out.fire_now : out.stale).push_back(std::move(*last));
    };

    for (const auto& t : store_.list_tasks()) {
        if (task_completed_for_day(t, today)) continue;
        std::vector<Occurrence> starts = occurrences_starting(t, from, now_epoch_s + 1, now_epoch_s);
        // A legacy one-off instant from an earlier day is reported once
        if (legacy_instant(t) && t.scheduled_epoch_s < from) starts.push_back(*occurrence_for_day(t, now_epoch_s));
        std::optional<ReminderEvent> last;
        int64_t last_at = 0;
        for (const auto& o : starts) {
            const std::string key = occurrence_key(t, o);
            if (store_.has_reminder_fired(key) || fired_clock_keys_.count(key) > 0) continue;
            store_.mark_reminder_fired(key, now_epoch_s);
            fired_clock_keys_.insert(key);
            const std::string day = day_bucket(o.start_epoch_s);
            if (is_session_task(t.id) || done.count(t.id + "|" + day) > 0 || off(day)) continue;
            if (last && o.start_epoch_s <= last_at) continue;
            last_at = o.start_epoch_s;
            last = make_reminder(SqliteStore::generate_id("rem"), as_occurrence(t, o), hhmm_of(o.start_min), last_at);
        }
        tell(std::move(last), last_at);
    }

    for (const auto& h : store_.list_habits()) {
        const int minute = h.enabled && h.trigger_type == TriggerType::Clock ? minute_of_day(h.trigger_spec) : -1;
        if (minute < 0) continue;
        std::optional<ReminderEvent> last;
        int64_t last_at = 0;
        for (int64_t day = local_day_of(from); day <= local_day_of(now_epoch_s); ++day) {
            const int64_t at = local_epoch_at(day, minute);
            if (at < from || at > now_epoch_s || h.last_fired_epoch_s >= at) continue;
            const std::string key = habit_fire_key(h, lucent::day_key(day));
            if (store_.has_reminder_fired(key) || fired_clock_keys_.count(key) > 0) continue;
            store_.mark_reminder_fired(key, now_epoch_s);
            fired_clock_keys_.insert(key);
            if (off(day_bucket(at))) continue;
            last_at = at;
            last = make_reminder(SqliteStore::generate_id("rem"), h, h.trigger_spec, at);
        }
        if (last && now_epoch_s - last_at <= recent_window_sec) store_.mark_habit_fired(h.id, now_epoch_s);
        tell(std::move(last), last_at);
    }

    std::stable_sort(out.stale.begin(), out.stale.end(), [](const ReminderEvent& a, const ReminderEvent& b) { return a.fire_epoch_s < b.fire_epoch_s; });
    return out;
}

std::vector<ReminderEvent> SchedulerEngine::reminders_from_text(const std::string& text) const {
    std::vector<ReminderEvent> out;
    const auto habits = store_.list_habits();
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        std::istringstream f(line);
        std::string kind, id, at_text, minutes, reason;
        if (!std::getline(f, kind, '\t') || !std::getline(f, id, '\t') || !std::getline(f, at_text, '\t') || !std::getline(f, minutes, '\t')) continue;
        std::getline(f, reason);
        const int64_t at = std::strtoll(at_text.c_str(), nullptr, 10);
        std::optional<ReminderEvent> ev;
        if (kind == "h") {
            const auto h = std::find_if(habits.begin(), habits.end(), [&](const HabitTrigger& x) { return x.id == id && x.enabled; });
            if (h != habits.end()) ev = make_reminder(SqliteStore::generate_id("rem"), *h, reason, at);
        } else if (const auto t = store_.get_task(id); t && !task_completed_for_day(*t, day_bucket(at)) && !is_session_task(id)) {
            ev = make_reminder(SqliteStore::generate_id("rem"), *t, reason, at);
        }
        if (!ev) continue;
        ev->duration_minutes = std::max(1, std::atoi(minutes.c_str()));
        add_once(out, std::move(*ev));
    }
    return out;
}

std::vector<ReminderEvent> SchedulerEngine::fire_anchor_event(TriggerType trigger, int64_t now_epoch_s) {
    std::vector<ReminderEvent> out;
    for (const auto& h : store_.list_habits()) {
        if (!h.enabled || h.trigger_type != trigger) continue;
        store_.mark_habit_fired(h.id, now_epoch_s);
        out.push_back(make_reminder(SqliteStore::generate_id("rem"), h, trigger_type_label(trigger), now_epoch_s));
    }
    return out;
}
std::vector<ReminderEvent> SchedulerEngine::complete_block(int64_t now_epoch_s) {
    // Finishing an After Block habit is not a focus block: it would set itself off again
    const bool chains = session_.active && session_.source_kind != "habit";
    if (!complete_active(now_epoch_s) || !chains) return {};
    return fire_anchor_event(TriggerType::AfterBlock, now_epoch_s);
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

std::optional<ShelfItem> SchedulerEngine::pick_free_time_suggestion(uint32_t pick) const {
    auto items = store_.list_shelf_items();
    std::erase_if(items, [](const ShelfItem& s) { return s.completed || s.bucket == LifeBucket::Work; });
    if (items.empty()) return std::nullopt;
    return items[pick % items.size()];
}

uint32_t SchedulerEngine::random_pick() { return std::random_device{}() & 0x0FFFFFFFu; }

} // namespace lucent