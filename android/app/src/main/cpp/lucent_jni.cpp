// JNI bridge between the Kotlin app and the shared C++ core. Every list and record crosses as
// JSON (written here, read with org.json on the Kotlin side), so a new field never needs a new
// signature. All state lives behind one mutex: the activity, the alarm receiver and the guard
// service share it in one process.

#include <jni.h>

#include "lucent/activity.hpp"
#include "lucent/categories.hpp"
#include "lucent/decision_cache.hpp"
#include "lucent/gemini_client.hpp"
#include "lucent/guard_engine.hpp"
#include "lucent/pad_synth.hpp"
#include "lucent/planner.hpp"
#include "lucent/recurrence.hpp"
#include "lucent/scheduler.hpp"
#include "lucent/sqlite_store.hpp"
#include "lucent/text_util.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

using namespace lucent;

namespace {

std::mutex g_mu;
DecisionCache g_cache;
SqliteStore g_db;
std::unique_ptr<SchedulerEngine> g_sched;
ActivityTracker g_tracker;
GuardEngine g_guard;
UsageCheckins g_checkins;
BlockLog g_block_log;
std::unordered_set<std::string> g_offline_blocked;
std::unordered_map<std::string, int64_t> g_ai_inflight;
std::function<void()> g_undo;
std::string g_state_path;
int64_t g_last_tick = 0;     // on the clock, for the time the app was gone
int64_t g_last_boot = 0;     // the same moment in seconds since the phone started, which no change of the clock moves
int64_t g_watched = 0;       // reminders have been looked for up to here
int64_t g_utility_until = 0;
int64_t g_last_flush = 0;

struct LastForeground {
    std::string app;
    std::string label;
    std::string domain;
    GuardTarget target;
    int64_t at = 0;
};
LastForeground g_last_fg;
// Reminders the clock has fired that no one has shown yet. Any call may advance the clock (the
// guard does every few seconds), and a fired reminder is marked in the database, so it waits here
// for nTick, nTakeDue or nCollectDue to hand it to the app.
std::vector<ReminderEvent> g_due;


// Plan Today and the prompts (lucent_plan.inl)
std::unique_ptr<Planner> g_planner;
TimeCheck g_time;
int64_t g_time_last = 0;
std::string g_time_place;
bool g_time_away = true, g_time_due = false;
int64_t g_break_until = 0;
int64_t g_closed_until = 0; // Lucent is paused as a whole: nothing reminds, asks or blocks
int64_t g_plan_after = 0;   // "In 30 Minutes"
int g_plan_later = 0;       // how often today
std::string g_plan_later_day;
int64_t g_due_checked = 0;
bool g_ask_next = false;
std::vector<ReminderEvent> g_missed; // for one card about everything missed, until it is answered
std::vector<ReminderEvent> g_open;   // handed to the app and not answered yet: they come back when Android ends the app
std::vector<ReminderEvent> g_after;  // chosen to start once the running block is over

int64_t now_epoch() noexcept { return static_cast<int64_t>(std::time(nullptr)); }

int64_t boot_s() noexcept { // also counts while the phone sleeps
    timespec t{};
    return clock_gettime(CLOCK_BOOTTIME, &t) == 0 ? static_cast<int64_t>(t.tv_sec) : 0;
}

void add_missed(ReminderEvent ev) {
    add_once(g_missed, std::move(ev));
    std::stable_sort(g_missed.begin(), g_missed.end(), [](const ReminderEvent& a, const ReminderEvent& b) { return a.fire_epoch_s < b.fire_epoch_s; });
}

std::vector<ReminderEvent> take_due_locked() {
    const int64_t now = now_epoch();
    if (g_closed_until > now) return {}; // they wait until Lucent is back
    // What came due while it was paused, too long ago to ring for, goes on the card
    std::erase_if(g_due, [&](const ReminderEvent& e) {
        if (now - e.fire_epoch_s <= 3600) return false;
        add_missed(e);
        return true;
    });
    std::vector<ReminderEvent> out = std::move(g_due);
    g_due.clear();
    return out;
}

// ---------------------------------------------------------------------------------------------
// Strings: JNI's own UTF conversions use modified UTF-8, which mangles emoji. Go through bytes.
// ---------------------------------------------------------------------------------------------

jclass string_class(JNIEnv* env) {
    static jclass cls = static_cast<jclass>(env->NewGlobalRef(env->FindClass("java/lang/String")));
    return cls;
}

std::string from_j(JNIEnv* env, jstring s) {
    if (!s) return {};
    static jmethodID get_bytes = env->GetMethodID(string_class(env), "getBytes", "(Ljava/lang/String;)[B");
    jstring cs = env->NewStringUTF("UTF-8");
    auto arr = static_cast<jbyteArray>(env->CallObjectMethod(s, get_bytes, cs));
    env->DeleteLocalRef(cs);
    if (!arr) return {};
    const jsize n = env->GetArrayLength(arr);
    std::string out(static_cast<size_t>(n), '\0');
    if (n > 0) env->GetByteArrayRegion(arr, 0, n, reinterpret_cast<jbyte*>(out.data()));
    env->DeleteLocalRef(arr);
    return out;
}

jstring to_j(JNIEnv* env, const std::string& s) {
    static jmethodID ctor = env->GetMethodID(string_class(env), "<init>", "([BLjava/lang/String;)V");
    const auto n = static_cast<jsize>(s.size());
    jbyteArray arr = env->NewByteArray(n);
    if (n > 0) env->SetByteArrayRegion(arr, 0, n, reinterpret_cast<const jbyte*>(s.data()));
    jstring cs = env->NewStringUTF("UTF-8");
    auto out = static_cast<jstring>(env->NewObject(string_class(env), ctor, arr, cs));
    env->DeleteLocalRef(arr);
    env->DeleteLocalRef(cs);
    return out;
}

// ---------------------------------------------------------------------------------------------
// JSON writer
// ---------------------------------------------------------------------------------------------

class JW {
public:
    JW& o() { sep(); s_ += '{'; first_.push_back(true); return *this; }
    JW& c() { s_ += '}'; first_.pop_back(); return *this; }
    JW& a() { sep(); s_ += '['; first_.push_back(true); return *this; }
    JW& ca() { s_ += ']'; first_.pop_back(); return *this; }
    JW& k(const char* key) { sep(); s_ += '"'; s_ += key; s_ += "\":"; after_key_ = true; return *this; }
    JW& s(const std::string& v) { sep(); s_ += '"'; s_ += GeminiClient::json_escape(v); s_ += '"'; return *this; }
    JW& n(int64_t v) { sep(); s_ += std::to_string(v); return *this; }
    JW& d(double v) {
        sep();
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%.6g", std::isfinite(v) ? v : 0.0);
        s_ += buf;
        return *this;
    }
    JW& b(bool v) { sep(); s_ += v ? "true" : "false"; return *this; }
    JW& null() { sep(); s_ += "null"; return *this; }
    JW& raw(const std::string& json) { sep(); s_ += json; return *this; }
    JW& ks(const char* key, const std::string& v) { return k(key).s(v); }
    JW& kn(const char* key, int64_t v) { return k(key).n(v); }
    JW& kd(const char* key, double v) { return k(key).d(v); }
    JW& kb(const char* key, bool v) { return k(key).b(v); }
    const std::string& str() const { return s_; }

private:
    void sep() {
        if (after_key_) { after_key_ = false; return; }
        if (!first_.empty()) {
            if (!first_.back()) s_ += ',';
            first_.back() = false;
        }
    }
    std::string s_;
    std::vector<bool> first_;
    bool after_key_ = false;
};

// ---------------------------------------------------------------------------------------------
// JSON readers (top-level keys of small trusted payloads from Kotlin)
// ---------------------------------------------------------------------------------------------

bool jhas(const std::string& j, const char* k) { return text::json_value_start(j, k, true) != std::string::npos; }
std::string jstr(const std::string& j, const char* k, const std::string& def = {}) {
    const auto v = text::json_string(j, k, true);
    return v ? *v : def;
}
int64_t jnum(const std::string& j, const char* k, int64_t def) {
    const auto v = text::json_number(j, k, true);
    return v ? static_cast<int64_t>(std::llround(*v)) : def;
}
double jdbl(const std::string& j, const char* k, double def) {
    const auto v = text::json_number(j, k, true);
    return v ? *v : def;
}
bool jbool(const std::string& j, const char* k, bool def) {
    const auto v = text::json_bool(j, k, true);
    return v ? *v : def;
}
std::string jobj(const std::string& j, const char* k) {
    const auto v = text::json_object(j, k);
    return v ? *v : std::string{};
}

// ---------------------------------------------------------------------------------------------
// Shared helpers
// ---------------------------------------------------------------------------------------------

void ensure_sched_locked() {
    if (!g_sched) g_sched = std::make_unique<SchedulerEngine>(g_db);
}

std::string day_b(int64_t now) { return g_sched->day_bucket(now); }

PadConfig make_pad_cfg(const std::string& seed, jint timbre, jfloat min_hz, jfloat max_hz, jfloat step_sec,
                       jint notes, jfloat attack, jfloat release, jfloat warmth_hz) {
    PadConfig c{};
    c.seed = seed.empty() ? "PAD-4F9A" : seed;
    c.timbre = static_cast<PadTimbre>(((timbre % 4) + 4) % 4);
    c.min_hz = min_hz;
    c.max_hz = max_hz;
    c.step_sec = step_sec;
    c.note_count = notes;
    c.attack_sec = attack;
    c.release_sec = release;
    c.warmth_hz = warmth_hz;
    return PadSynth::sanitized(c);
}

void write_pad(JW& w, const PadConfig& p) {
    w.o().ks("seed", p.seed).kn("timbre", static_cast<int>(p.timbre))
        .kd("min_hz", p.min_hz).kd("max_hz", p.max_hz).kd("step_sec", p.step_sec)
        .kn("notes", p.note_count).kd("attack", p.attack_sec).kd("release", p.release_sec)
        .kd("warmth", p.warmth_hz).c();
}

PadConfig read_pad(const std::string& obj, const PadConfig& base) {
    if (obj.empty()) return base;
    PadConfig p = base;
    p.seed = jstr(obj, "seed", base.seed);
    if (p.seed.empty()) p.seed = PadSynth::random_seed();
    p.timbre = static_cast<PadTimbre>(std::clamp<int64_t>(jnum(obj, "timbre", static_cast<int>(base.timbre)), 0, 3));
    p.min_hz = static_cast<float>(jdbl(obj, "min_hz", base.min_hz));
    p.max_hz = static_cast<float>(jdbl(obj, "max_hz", base.max_hz));
    p.step_sec = static_cast<float>(jdbl(obj, "step_sec", base.step_sec));
    p.note_count = static_cast<int>(jnum(obj, "notes", base.note_count));
    p.attack_sec = static_cast<float>(jdbl(obj, "attack", base.attack_sec));
    p.release_sec = static_cast<float>(jdbl(obj, "release", base.release_sec));
    p.warmth_hz = static_cast<float>(jdbl(obj, "warmth", base.warmth_hz));
    return PadSynth::sanitized(p);
}

void write_rule(JW& w, const RepeatRule& r) {
    w.o().kn("freq", static_cast<int>(r.freq)).kn("interval", r.interval).kn("weekdays", r.weekdays)
        .kn("monthly", static_cast<int>(r.monthly)).kn("end", static_cast<int>(r.end))
        .ks("until", r.until).kn("count", r.count).c();
}

RepeatRule read_rule(const std::string& obj) {
    RepeatRule r{};
    if (obj.empty()) return r;
    r.freq = static_cast<RepeatFreq>(std::clamp<int64_t>(jnum(obj, "freq", 0), 0, 3));
    r.interval = static_cast<int>(std::clamp<int64_t>(jnum(obj, "interval", 1), 1, 99));
    r.weekdays = static_cast<uint8_t>(jnum(obj, "weekdays", 0) & 0x7F);
    r.monthly = static_cast<MonthlyBy>(std::clamp<int64_t>(jnum(obj, "monthly", 0), 0, 2));
    r.end = static_cast<RepeatEnd>(std::clamp<int64_t>(jnum(obj, "end", 0), 0, 2));
    r.until = jstr(obj, "until");
    r.count = static_cast<int>(std::clamp<int64_t>(jnum(obj, "count", 0), 0, 999));
    return r;
}

std::string date_at(int64_t day, int start_min, int64_t today) {
    return (day == today ? std::string("Today") : (day == today + 1 ? std::string("Tomorrow") : short_date(day, today))) +
           ", " + hhmm_of(start_min);
}

// Match rules travel as one object: {"exe", "title", "url", "package", "not_exe", …, "all"}, the combinations
// as rule_match::all_to_text() writes them
void write_match(JW& w, const MatchRules& r) {
    w.o().ks("exe", r.exe).ks("title", r.title).ks("url", r.url).ks("package", r.package)
        .ks("not_exe", r.not_exe).ks("not_title", r.not_title).ks("not_url", r.not_url).ks("not_package", r.not_package)
        .ks("all", rule_match::all_to_text(r.all)).c();
}

MatchRules read_match(const std::string& obj) {
    return rule_match::tidy(MatchRules{jstr(obj, "exe"), jstr(obj, "title"), jstr(obj, "url"), jstr(obj, "package"),
                                       jstr(obj, "not_exe"), jstr(obj, "not_title"), jstr(obj, "not_url"), jstr(obj, "not_package"),
                                       rule_match::all_from_text(jstr(obj, "all"))});
}

// All steps of a task or item, the first 5-minute one first
void write_steps(JW& w, const std::string& first, const std::string& more) {
    w.k("steps").a();
    for (const auto& s : checklist::steps_of(first, more)) w.s(s);
    w.ca();
}

// "steps" from a dialog: one a line, the first one first
template <typename Item>
void read_steps(const std::string& j, Item& item) {
    if (!jhas(j, "steps")) return;
    const std::vector<std::string> steps = checklist::steps_of({}, jstr(j, "steps"));
    item.tiny_action = steps.empty() ? std::string() : steps.front();
    item.steps = checklist::more_of(steps);
}

void write_task(JW& w, const TaskBlock& t, int64_t now, int64_t today, const std::string& logical) {
    w.o().ks("id", t.id).ks("title", t.title).ks("description", t.description).ks("start_time", t.start_time).ks("end_time", t.end_time)
        .kn("dur", t.duration_minutes).kn("strict", static_cast<int>(t.strictness)).kn("bucket", static_cast<int>(t.bucket))
        .ks("tiny", t.tiny_action).ks("launch", t.launch_target).ks("allowed_summary", rule_match::rules_summary(t.allowed))
        .ks("start_date", t.start_date).kb("completed", t.completed).kb("active", t.active)
        .ks("status", t.status).kn("snooze", t.snooze_count)
        .kb("done_today", task_completed_for_day(t, logical));
    write_steps(w, t.tiny_action, t.steps);
    w.k("allowed");
    write_match(w, t.allowed);
    w.k("repeat");
    write_rule(w, t.repeat);
    w.k("pad");
    write_pad(w, t.pad);
    const int64_t first = task_first_day(t);
    w.kn("first_day_epoch", first == kNoDay ? today : first);
    w.ks("first_day", day_key(first == kNoDay ? today : first));
    w.ks("repeat_label", task_is_repeating(t) ? repeat_rule_label(t.repeat, first == kNoDay ? today : first, today) : "Once");
    w.kn("exceptions", static_cast<int64_t>(t.exceptions.size()));
    const auto occ = g_sched->occurrence_for_day(t, now);
    w.k("today");
    if (occ && SqliteStore::compute_day_bucket(occ->start_epoch_s, g_sched->reset_hour()) == logical) {
        w.o().kn("start", occ->start_min).kn("dur", occ->duration_min).kb("moved", occ->moved)
            .ks("series_day", day_key(occ->series_day)).ks("day", day_key(occ->day))
            .kn("epoch", occ->start_epoch_s).c();
    } else {
        w.null();
    }
    const Occurrence nx = next_occurrence_after(t, now, now);
    w.ks("next_label", nx.start_epoch_s > 0 ? date_at(nx.day, nx.start_min, today) : std::string());
    w.c();
}

void write_reminder(JW& w, const ReminderEvent& ev) { // "reason": how late it is by now, "anchor": what it was for
    w.o().ks("id", ev.id).ks("source_id", ev.source_id).kb("habit", ev.is_habit).ks("title", ev.title)
        .ks("tiny", ev.tiny_action).ks("launch", ev.launch_target).kn("strict", static_cast<int>(ev.strictness))
        .kn("bucket", static_cast<int>(ev.bucket)).kn("dur", ev.duration_minutes).ks("reason", reminder_when(ev, now_epoch())).ks("anchor", ev.trigger_reason)
        .kn("fire", ev.fire_epoch_s);
    w.k("pad");
    write_pad(w, ev.pad);
    w.c();
}

std::string reminders_json(const std::vector<ReminderEvent>& evs) {
    JW w;
    w.a();
    for (const auto& ev : evs) write_reminder(w, ev);
    w.ca();
    return w.str();
}

void write_session(JW& w, const ActiveSession& s) {
    w.o().kb("active", s.active).kb("running", s.running).kb("tiny", s.tiny_mode).kb("extended", s.extended_from_tiny)
        .kb("soft_ended", s.soft_ended).ks("task_id", s.task_id).ks("source", s.source_kind).ks("anchor", s.habit_anchor)
        .ks("title", s.title).ks("context", s.context_cluster).ks("description", s.description)
        .ks("tiny_action", s.tiny_action).ks("launch", s.launch_target)
        .kn("bucket", static_cast<int>(s.bucket)).kn("strict", static_cast<int>(s.strictness))
        .kn("total", s.total_seconds).kn("remaining", s.remaining_seconds).kn("elapsed", s.elapsed_seconds)
        .kn("started", s.started_epoch_s).kn("ended", s.ended_epoch_s).ks("used_start", s.used_start).kb("can_cancel", session_can_cancel(s))
        .kn("pauses_used", s.pauses_used).kn("paused_sec", s.paused_sec).kn("pause_left", s.pause_left_sec).kn("pause_wait", s.pause_wait_sec);
    const PauseState pause = pause_state(s);
    w.ks("pause_label", pause_label(pause)).ks("pause_problem", pause_problem(s)).kn("pauses_left", pause.left).kb("pause_limited", pause.limited);
    // The block on hold for this habit, and how strict the one is whose blocking is on (0: not strict)
    const ActiveSession& g = g_sched->guarded();
    w.ks("held_title", g_sched->held() ? g_sched->held()->title : std::string()).ks("held_task", g_sched->held() ? g_sched->held()->task_id : std::string()).kn("guard_strict", session_is_strict(g) ? static_cast<int>(g.strictness) : 0);
    w.k("pad");
    write_pad(w, s.pad);
    w.k("allowed");
    write_match(w, s.allowed);
    w.ks("checks", checklist::to_text(s.checklist)).ks("pickup", s.pickup).kn("next", checklist::next_index(s.checklist, s.pickup));
    w.k("checklist").a();
    for (const auto& c : s.checklist) w.o().ks("text", c.text).kb("done", c.done).c();
    w.ca().c();
}

void write_shelf(JW& w, const ShelfItem& s) {
    w.o();
    write_steps(w, s.tiny_action, s.steps);
    w.ks("id", s.id).kn("shelf", s.shelf).kn("bucket", static_cast<int>(s.bucket)).ks("title", s.title).kn("est", s.est_minutes)
        .ks("energy", s.energy_level).ks("progress", s.progress_cursor).ks("launch", s.launch_target)
        .ks("tiny", s.tiny_action).ks("due", s.due_day).ks("due_label", due_label(s.due_day, local_day_of(now_epoch()))).c();
}

// The session and the utility unlock survive the process being killed: Android stops apps in the
// background far more often than Windows. `saved_at` is the instant `remaining` was true, so a
// running block is wound forward by the time the process was gone.
void save_state_locked() {
    if (g_state_path.empty() || !g_sched) return;
    JW w;
    w.o().kn("saved_at", g_last_tick > 0 ? g_last_tick : now_epoch()).kn("utility_until", g_utility_until)
        .kn("break_until", g_break_until).kn("closed_until", g_closed_until)
        .kn("plan_after", g_plan_after).kn("plan_later", g_plan_later).ks("plan_later_day", g_plan_later_day).kb("ask_next", g_ask_next)
        .kn("watched", g_watched);
    std::vector<ReminderEvent> waiting = g_open;
    for (const auto& e : g_due) add_once(waiting, e);
    w.ks("reminders", reminders_to_text(waiting)).ks("missed", reminders_to_text(g_missed)).ks("after", reminders_to_text(g_after));
    w.k("session");
    write_session(w, g_sched->session());
    if (g_sched->held()) {
        w.k("held");
        write_session(w, *g_sched->held());
    }
    w.c();
    // Written beside the old file and swapped in, so a kill mid-write never leaves half a session
    const std::string tmp = g_state_path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << w.str();
        f.flush();
        if (!f) return;
    }
    std::rename(tmp.c_str(), g_state_path.c_str());
}

ActiveSession read_session(const std::string& so, int64_t now) {
    ActiveSession s{};
    s.active = jbool(so, "active", false);
    s.running = jbool(so, "running", false);
    s.tiny_mode = jbool(so, "tiny", false);
    s.extended_from_tiny = jbool(so, "extended", false);
    s.soft_ended = jbool(so, "soft_ended", false);
    s.task_id = jstr(so, "task_id");
    s.source_kind = jstr(so, "source", "block");
    s.habit_anchor = jstr(so, "anchor");
    s.title = jstr(so, "title");
    s.context_cluster = jstr(so, "context");
    s.description = jstr(so, "description");
    s.tiny_action = jstr(so, "tiny_action");
    s.checklist = checklist::from_text(jstr(so, "checks"));
    s.pickup = jstr(so, "pickup");
    s.launch_target = jstr(so, "launch");
    s.used_start = jstr(so, "used_start");
    s.allowed = read_match(jobj(so, "allowed"));
    s.bucket = static_cast<LifeBucket>(std::clamp<int64_t>(jnum(so, "bucket", 0), 0, 3));
    s.strictness = static_cast<Strictness>(std::clamp<int64_t>(jnum(so, "strict", 1), 1, 4));
    s.total_seconds = static_cast<int>(jnum(so, "total", 0));
    s.remaining_seconds = static_cast<int>(jnum(so, "remaining", 0));
    s.elapsed_seconds = static_cast<int>(jnum(so, "elapsed", 0));
    s.started_epoch_s = jnum(so, "started", now);
    s.ended_epoch_s = jnum(so, "ended", 0);
    s.pauses_used = static_cast<int>(jnum(so, "pauses_used", 0));
    s.paused_sec = static_cast<int>(jnum(so, "paused_sec", 0));
    s.pause_left_sec = static_cast<int>(jnum(so, "pause_left", 0));
    s.pause_wait_sec = static_cast<int>(jnum(so, "pause_wait", 0));
    s.pad = read_pad(jobj(so, "pad"), PadConfig{});
    if (const auto t = s.task_id.empty() ? std::nullopt : g_db.get_task(s.task_id)) {
        if (!t->active) s.active = false; // finished elsewhere
        // Saved by a version that kept the whitelist as text: the block has it converted
        else if (jobj(so, "allowed").empty()) s.allowed = t->allowed;
    } else if (!s.task_id.empty() && !session_is_locked(s)) {
        s.active = false; // its task was deleted
    }
    return s;
}

// False when the file holds no session to bring back. A block's end does not wait for the app: the next tick takes
// the time it was gone off, and one that is over asks whether it was finished.
bool restore_state_locked(int64_t now) {
    std::ifstream f(g_state_path, std::ios::binary);
    if (!f) return false;
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string j = ss.str();
    g_utility_until = jnum(j, "utility_until", 0);
    g_break_until = jnum(j, "break_until", 0);
    g_closed_until = jnum(j, "closed_until", 0);
    g_plan_after = jnum(j, "plan_after", 0);
    g_plan_later = static_cast<int>(jnum(j, "plan_later", 0));
    g_plan_later_day = jstr(j, "plan_later_day");
    g_ask_next = jbool(j, "ask_next", false);
    const int64_t saved_at = jnum(j, "saved_at", now);
    g_watched = std::min(now, jnum(j, "watched", saved_at));

    const std::string so = jobj(j, "session"), ho = jobj(j, "held");
    ActiveSession s = so.empty() ? ActiveSession{} : read_session(so, now);
    std::optional<ActiveSession> held;
    if (!ho.empty()) held = read_session(ho, now);
    if (held && !held->active) held.reset();
    if (!s.active && held) s = *std::exchange(held, std::nullopt);
    const bool active = s.active;
    if (active) {
        g_sched->put_session(std::move(s), std::move(held));
        g_last_tick = std::min(saved_at, now);
        g_last_boot = 0;
    }
    // What nobody has answered: within the last hour it reminds again, the rest shares a card
    for (auto& e : g_sched->reminders_from_text(jstr(j, "reminders"))) now - e.fire_epoch_s <= 3600 ? add_once(g_due, std::move(e)) : add_missed(std::move(e));
    for (auto& e : g_sched->reminders_from_text(jstr(j, "missed"))) add_missed(std::move(e));
    g_after = g_sched->reminders_from_text(jstr(j, "after"));
    return active;
}
// The time since the last tick, applied to the session in one step, and what came due in it. A phone that sleeps is one
// put down to work: that time counts.
SchedulerTickResult wall_tick_locked(int64_t now) {
    tzset(); // the time zone may have changed
    const int64_t boot = boot_s();
    const int64_t gone = g_last_boot > 0 && boot > 0 ? boot - g_last_boot : g_last_tick > 0 ? now - g_last_tick : 0;
    const int64_t dt = std::clamp<int64_t>(gone, 0, 10LL * 365 * 86400);
    g_last_tick = now;
    g_last_boot = boot;
    const bool was_soft = g_sched->session().soft_ended;
    SchedulerTickResult r = g_sched->tick(static_cast<int>(dt), now);
    const size_t waited = g_due.size() + g_missed.size();
    for (auto& e : r.fired_reminders) add_once(g_due, e);
    for (auto& e : r.missed) add_missed(e);
    if (g_closed_until <= now) {
        if (g_watched == 0 || now - g_watched >= 59) {
            const auto missed = g_sched->collect_missed_reminders(now, g_watched);
            for (const auto& e : missed.stale) add_missed(e);
            for (const auto& e : missed.fire_now) missed.stale.empty() ? add_once(g_due, e) : add_missed(e);
        }
        g_watched = now;
    }
    if (r.soft_block_ended || was_soft != g_sched->session().soft_ended || waited != g_due.size() + g_missed.size()) save_state_locked();
    return r;
}

// Reminders on their way to the app, as JSON. Until they are answered (nAnswered) they are kept.
std::string hand_out_locked(const std::vector<ReminderEvent>& evs) {
    for (const auto& e : evs) add_once(g_open, e);
    if (!evs.empty()) save_state_locked();
    return reminders_json(evs);
}
// The settings, with Off-Duty ended once its day is over
AppSettings settings_locked(int64_t now) {
    ensure_sched_locked();
    auto s = g_db.load_settings();
    if (end_off_duty_if_over(s, day_b(now))) g_db.save_settings(s);
    return s;
}

// Today's seconds toward each rule with a daily limit
std::unordered_map<std::string, int64_t> used_map_locked(const std::vector<CategoryRule>& rules, const std::string& day) {
    std::unordered_map<std::string, int64_t> used;
    for (const auto& g : rules) {
        if (g.has_limit()) used[g.id] = g_db.compute_used_seconds(g.id, day) + g_guard.open_span_extra_seconds(g.id, day);
    }
    return used;
}

// The Tier 3 request for `tgt`, or empty when nothing identifies it or a check for it is in flight.
std::string ai_request_locked(JW& w, const GuardTarget& tgt, int64_t now) {
    const std::string ctx = GuardEngine::session_context_cluster(g_sched->guarded());
    const GuardTarget etgt = GuardEngine::enrich_target(tgt);
    const std::string target_key = GuardEngine::build_cache_target(etgt);
    if (target_key.empty()) return {};
    const std::string norm = DecisionCache::normalize_key(ctx, target_key);
    if (auto it = g_ai_inflight.find(norm); it != g_ai_inflight.end() && now - it->second < 30) return {};
    g_ai_inflight[norm] = now;
    const std::string url_or_app = !etgt.url.empty() ? etgt.url : (!etgt.domain.empty() ? etgt.domain : etgt.app_exe);
    const std::string body = GeminiClient::build_guard_decision_request(ctx, g_sched->guarded().description, g_sched->guarded().tiny_action, url_or_app, etgt.window_title);
    w.o().ks("context", ctx).ks("target_key", target_key).ks("norm", norm).ks("body", body).c();
    return norm;
}

void flush_locked(int64_t now, bool finalize) {
    if (finalize) {
        auto act = g_tracker.finalize_current(now);
        auto sp = g_guard.finalize_open_span(now);
        ActivityEvent act_copy{};
        ActivityEvent* act_ptr = nullptr;
        if (act) { act_copy = *act; act_ptr = &act_copy; }
        const UsageSpan* sp_ptr = sp ? &(*sp) : nullptr;
        if (act_ptr || sp_ptr) g_db.flush_periodic_batch(nullptr, act_ptr, sp_ptr);
        g_last_flush = now;
        return;
    }
    ActivityEvent* act_ptr = g_tracker.is_dirty() ? g_tracker.current_event_mut() : nullptr;
    const UsageSpan* sp_ptr = g_guard.is_span_dirty() ? g_guard.open_span() : nullptr;
    g_last_flush = now;
    if (!act_ptr && !sp_ptr) return;
    if (g_db.flush_periodic_batch(nullptr, act_ptr, sp_ptr)) {
        if (act_ptr) g_tracker.mark_clean();
        if (sp_ptr) g_guard.mark_span_clean();
    }
}

// Statistics read stored time only, so the app in use is stored before they are worked out.
void store_current_locked() {
    ActivityEvent* cur = g_tracker.is_dirty() ? g_tracker.current_event_mut() : nullptr;
    if (cur && g_db.upsert_activity_event(*cur)) g_tracker.mark_clean();
}

std::vector<std::string> range_buckets(int64_t now, int range_days, int reset_hour) {
    if (range_days <= 0) return {};
    return SqliteStore::compute_recent_day_buckets(now, range_days, reset_hour);
}

// The last 7 days of activity, per window: what rules are previewed on and apps are suggested from
std::vector<WindowTime> recent_windows_locked() {
    store_current_locked();
    return rule_match::window_times(g_db.list_window_totals(range_buckets(now_epoch(), 7, g_db.load_settings().daily_reset_hour)));
}

ProgressSummary progress_locked(int64_t now, int range_days) {
    const auto set = g_db.load_settings();
    ProgressOptions opts{};
    opts.range_days = range_days;
    opts.consistency_window_days = set.consistency_window_days;
    opts.consistency_target_pct = set.consistency_target_pct;
    opts.daily_baseline_minutes = set.daily_baseline_minutes;
    const std::vector<std::string> q = (range_days <= 0)
        ? std::vector<std::string>{}
        : SqliteStore::compute_recent_day_buckets(now, 60, set.daily_reset_hour);
    const auto& s = g_sched->session();
    store_current_locked();
    return ActivityTracker::compute_progress(
        now, set.daily_reset_hour, opts, g_db.list_session_logs(q), g_db.list_hour_totals(q),
        g_db.list_milestone_events(q), g_db.list_category_rules(), g_db.list_limit_totals(q),
        nullptr, (s.active && s.elapsed_seconds > 0) ? s.elapsed_seconds : 0);
}

ActivitySummary activity_locked(int64_t now, int range_days, const std::string& filter) {
    const auto set = g_db.load_settings();
    store_current_locked();
    return g_db.activity_summary(range_buckets(now, range_days, set.daily_reset_hour), filter);
}

void write_point(JW& w, const DailyProgressPoint& p) {
    w.o().ks("day", p.day_bucket).ks("label", p.short_label).kn("focus", p.focus_seconds).kn("work", p.work_seconds)
        .kn("hobby", p.hobby_seconds).kn("fun", p.fun_seconds).kn("drift", p.drift_seconds)
        .kn("blocks", p.completed_blocks).kb("qualified", p.qualified).kb("light", p.light_day).c();
}

void write_item_totals(JW& w, const std::vector<ActivityItemTotal>& items) {
    w.a();
    for (const auto& it : items) {
        w.o().ks("label", it.label).ks("category", it.category).kn("bucket", static_cast<int>(it.bucket))
            .kn("seconds", it.seconds).c();
    }
    w.ca();
}

int reclassify_locked() {
    const auto rules = g_db.list_category_rules();
    const int updated = g_db.reclassify_activity_events(rules);
    if (auto* cur = g_tracker.current_event_mut(); cur && !cur->is_afk) {
        const auto cls = ActivityTracker::classify(cur->app_exe, cur->window_title, cur->domain, cur->url, false, rules);
        cur->category = cls.category;
        cur->bucket = cls.bucket;
    }
    return updated;
}

void refresh_session_from_task_locked(const TaskBlock& t) {
    auto& s = g_sched->guarded();
    if (!s.active || s.task_id != t.id) return;
    if (session_is_locked(s)) return; // a running Lockdown block keeps its settings until it ends
    s.title = s.tiny_mode ? (t.title + " (5 min)") : t.title;
    s.context_cluster = (!t.context_cluster.empty() && t.context_cluster != "general") ? t.context_cluster : t.title;
    s.description = t.description;
    g_sched->refresh_steps(t);
    s.launch_target = t.launch_target;
    s.allowed = t.allowed;
    s.strictness = t.strictness;
    s.bucket = t.bucket;
    s.pad = t.pad;
    save_state_locked();
}

void write_category_rule(JW& w, const CategoryRule& r) {
    w.o().ks("id", r.id).ks("name", r.name).ks("category", r.category)
        .kn("limit_sec", r.daily_limit_sec).kn("checkin_sec", r.checkin_every_sec).kb("allow_off_duty", r.allow_off_duty)
        .kn("bucket", categories::bucket_index(r.category, r.bucket))
        .ks("matches", rule_match::matches_summary(r.rules)).ks("exclusions", rule_match::exclusions_summary(r.rules));
    w.k("rules");
    write_match(w, r.rules);
    w.c();
}

std::string timestamp_short() {
    const std::time_t tt = std::time(nullptr);
    std::tm tm_val{};
    localtime_r(&tt, &tm_val);
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%02d-%02d %02d:%02d", tm_val.tm_mon + 1, tm_val.tm_mday, tm_val.tm_hour, tm_val.tm_min);
    return buf;
}

} // namespace

extern "C" {

// ---------------------------------------------------------------------------------------------
// Setup and sound
// ---------------------------------------------------------------------------------------------

JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nInit(JNIEnv* env, jclass, jstring jdb, jstring jstate) {
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_db.is_open()) return JNI_TRUE;
    const bool ok = g_db.open(from_j(env, jdb), /*seed_if_empty=*/false);
    ensure_sched_locked();
    g_state_path = from_j(env, jstate);
    if (ok) {
        const int64_t now = now_epoch();
        if (g_db.add_default_category_rules()) g_db.reclassify_activity_events(g_db.list_category_rules());
        g_cache.load_from_store(g_db);
        g_sched->set_reset_hour(g_db.load_settings().daily_reset_hour);
        g_sched->sync_from_store(now);
        g_last_tick = now;
        // The database marks a block active but not how long it has run. Without that record it is
        // ended: started afresh it would guard for its full length again after every restart.
        if (!restore_state_locked(now) && g_sched->session().active) {
            g_sched->stop_active(now, /*log_partial=*/false);
            save_state_locked();
        }
    }
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nativeRandomSeed(JNIEnv* env, jclass) {
    return to_j(env, PadSynth::random_seed());
}

JNIEXPORT jfloatArray JNICALL
Java_com_lucent_app_LucentCore_nativeComputeMotifNorms(
    JNIEnv* env, jclass, jstring jseed, jint timbre, jfloat min_hz, jfloat max_hz,
    jfloat step_sec, jint notes, jfloat attack, jfloat release, jfloat warmth_hz) {
    const auto cfg = make_pad_cfg(from_j(env, jseed), timbre, min_hz, max_hz, step_sec, notes, attack, release, warmth_hz);
    const auto motif = PadSynth::compute_motif(cfg);
    jfloatArray arr = env->NewFloatArray(static_cast<jsize>(motif.size()));
    std::vector<jfloat> norms(motif.size());
    for (size_t i = 0; i < motif.size(); ++i) norms[i] = motif[i].norm;
    env->SetFloatArrayRegion(arr, 0, static_cast<jsize>(norms.size()), norms.data());
    return arr;
}

JNIEXPORT jshortArray JNICALL
Java_com_lucent_app_LucentCore_nativeSynthesizePadPcm16(
    JNIEnv* env, jclass, jstring jseed, jint timbre, jfloat min_hz, jfloat max_hz,
    jfloat step_sec, jint notes, jfloat attack, jfloat release, jfloat warmth_hz, jint sample_rate) {
    const auto cfg = make_pad_cfg(from_j(env, jseed), timbre, min_hz, max_hz, step_sec, notes, attack, release, warmth_hz);
    const auto pcm = PadSynth::synthesize_pcm16(cfg, sample_rate);
    jshortArray arr = env->NewShortArray(static_cast<jsize>(pcm.size()));
    env->SetShortArrayRegion(arr, 0, static_cast<jsize>(pcm.size()), reinterpret_cast<const jshort*>(pcm.data()));
    return arr;
}

// ---------------------------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------------------------

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nSettings(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    const auto s = settings_locked(now_epoch());
    JW w;
    w.o().kb("sightline", s.sightline_enabled).kb("off_duty", s.off_duty).kb("tracking", s.activity_tracking_enabled)
        .kb("enforcement", s.guard_enforcement_enabled).kn("reset_hour", s.daily_reset_hour)
        .kn("goal_window", s.consistency_window_days).kn("goal_target", s.consistency_target_pct)
        .kn("goal_baseline", s.daily_baseline_minutes).kb("fullscreen", s.fullscreen_breakthrough)
        .kb("morning_plan", s.morning_plan).kb("time_checks", s.time_checks).kn("task_from", s.task_from_min).kn("task_to", s.task_to_min)
        .kn("closed_until", g_closed_until);
    w.k("pad");
    write_pad(w, s.default_pad);
    w.c();
    return to_j(env, w.str());
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nSaveSettings(JNIEnv* env, jclass, jstring jjson) {
    std::lock_guard<std::mutex> lock(g_mu);
    const std::string j = from_j(env, jjson);
    auto s = g_db.load_settings();
    s.sightline_enabled = jbool(j, "sightline", s.sightline_enabled);
    s.off_duty = jbool(j, "off_duty", s.off_duty);
    s.activity_tracking_enabled = jbool(j, "tracking", s.activity_tracking_enabled);
    s.guard_enforcement_enabled = jbool(j, "enforcement", s.guard_enforcement_enabled);
    s.fullscreen_breakthrough = jbool(j, "fullscreen", s.fullscreen_breakthrough);
    s.morning_plan = jbool(j, "morning_plan", s.morning_plan);
    s.time_checks = jbool(j, "time_checks", s.time_checks);
    const auto from = static_cast<int>(std::clamp<int64_t>(jnum(j, "task_from", s.task_from_min), 0, 24 * 60 - 1));
    const auto to = static_cast<int>(std::clamp<int64_t>(jnum(j, "task_to", s.task_to_min), 0, 24 * 60 - 1));
    if (from != to) { s.task_from_min = from; s.task_to_min = to; }
    if (g_planner) g_planner->set_hours({s.task_from_min, s.task_to_min});
    s.consistency_window_days = static_cast<int>(std::clamp<int64_t>(jnum(j, "goal_window", s.consistency_window_days), 7, 30));
    s.consistency_target_pct = static_cast<int>(std::clamp<int64_t>(jnum(j, "goal_target", s.consistency_target_pct), 0, 100));
    s.daily_baseline_minutes = static_cast<int>(std::clamp<int64_t>(jnum(j, "goal_baseline", s.daily_baseline_minutes), 5, 120));
    if (jhas(j, "pad")) s.default_pad = read_pad(jobj(j, "pad"), s.default_pad);
    // Tracking off: the open interval ends now instead of stretching to the next sample
    if (!s.activity_tracking_enabled) flush_locked(now_epoch(), true);
    g_db.save_settings(s);
}

// ---------------------------------------------------------------------------------------------
// Lists
// ---------------------------------------------------------------------------------------------

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nTasks(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    const int64_t today = local_day_of(now);
    const std::string logical = day_b(now);
    JW w;
    w.a();
    for (const auto& t : g_db.list_tasks()) write_task(w, t, now, today, logical);
    w.ca();
    return to_j(env, w.str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nTask(JNIEnv* env, jclass, jstring jid) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const auto t = g_db.get_task(from_j(env, jid));
    if (!t) return to_j(env, "");
    const int64_t now = now_epoch();
    JW w;
    write_task(w, *t, now, local_day_of(now), day_b(now));
    return to_j(env, w.str());
}

// "Today, Fri 18 Dec", "Tomorrow, …", "Yesterday, …", else the short date.
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nDayLabel(JNIEnv* env, jclass, jstring jday) {
    int64_t day = 0;
    const int64_t today = local_day_of(now_epoch());
    if (!parse_day_key(from_j(env, jday), day)) day = today;
    const int64_t d = day - today;
    const char* rel = d == 0 ? "Today, " : (d == 1 ? "Tomorrow, " : (d == -1 ? "Yesterday, " : ""));
    return to_j(env, rel + short_date(day, today));
}

// The block composer's live hints, as the desktop works them out: the rule in words or why it
// cannot be saved, its next three days, what it overlaps, and the monthly options for its day.
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nComposerHints(JNIEnv* env, jclass, jstring jjson) {
    std::lock_guard<std::mutex> lock(g_mu);
    const std::string j = from_j(env, jjson);
    const int64_t now = now_epoch();
    const int64_t today = local_day_of(now);
    int64_t first = today;
    parse_day_key(jstr(j, "first_day"), first);
    const RepeatRule r = read_rule(jobj(j, "rule"));
    const int st = static_cast<int>(jnum(j, "start", -1));
    const int du = static_cast<int>(jnum(j, "dur", -1));
    const std::string editing = jstr(j, "editing_id");

    TaskBlock preview{};
    preview.id = editing;
    preview.repeat = r;
    preview.start_date = day_key(first);
    preview.start_time = hhmm_of(std::max(0, st));
    preview.duration_minutes = std::max(1, du);
    if (const auto old = editing.empty() ? std::nullopt : g_db.get_task(editing)) preview.exceptions = old->exceptions;

    JW w;
    w.o();
    std::string problem;
    if (r.freq != RepeatFreq::None) {
        problem = repeat_rule_problem(r, first);
        if (!problem.empty()) {
            w.ks("summary", problem).kb("rule_error", true);
        } else {
            w.ks("summary", repeat_rule_label(r, first, today) + ".").kb("rule_error", false);
            const std::string next = next_days_text(preview, now);
            w.ks("moved_today", moved_today_text(preview, today));
            w.ks("next", next.empty() ? std::string("This repeat has ended.") : "Next: " + next);
        }
    }
    w.k("monthly").a();
    for (int by = 0; by < 3; ++by) {
        w.o().ks("label", monthly_by_label(static_cast<MonthlyBy>(by), first))
            .kb("available", monthly_by_available(static_cast<MonthlyBy>(by), first)).c();
    }
    w.ca();

    // Overlaps over the next 120 days, grouped by block
    std::string overlap;
    if (st >= 0 && du > 0 && problem.empty()) {
        std::vector<int64_t> days;
        if (r.freq == RepeatFreq::None) {
            days.push_back(first);
        } else {
            const int64_t from = std::max(first, today);
            int64_t d = from;
            while (days.size() < 40) {
                d = next_series_day(preview, d);
                if (d == kNoDay || d > from + 120) break;
                if (!find_exception(preview, d)) days.push_back(d); // a day changed on its own does not run at this time
                ++d;
            }
        }
        const auto tasks = g_db.list_tasks();
        struct Hit { size_t task; std::vector<int64_t> days; Occurrence o; };
        std::vector<Hit> hits;
        const int en = st + du;
        for (const int64_t d : days) {
            for (size_t ti = 0; ti < tasks.size(); ++ti) {
                if (!editing.empty() && tasks[ti].id == editing) continue;
                for (const Occurrence& o : occurrences_on(tasks[ti], d, now)) {
                    if (!(o.start_min < en && st < o.start_min + o.duration_min)) continue;
                    auto h = std::find_if(hits.begin(), hits.end(), [&](const Hit& x) { return x.task == ti; });
                    if (h == hits.end()) hits.push_back(Hit{ti, {d}, o});
                    else if (h->days.back() != d) h->days.push_back(d);
                }
            }
        }
        const auto weekly = [](const RepeatRule& x) {
            return x.freq != RepeatFreq::None && x.interval == 1 && (x.freq == RepeatFreq::Weekly || x.freq == RepeatFreq::Daily);
        };
        std::vector<std::string> parts;
        for (const Hit& h : hits) {
            const TaskBlock& other = tasks[h.task];
            std::string when;
            if (h.days.size() == 1) {
                when = short_date(h.days.front(), today);
            } else if (!weekly(r) || !weekly(other.repeat)) {
                when = "from " + short_date(h.days.front(), today);
            } else {
                uint8_t m = 0;
                for (const int64_t d : h.days) m = static_cast<uint8_t>(m | (1u << weekday_of(d)));
                when = (m == 0x7Fu) ? "every day" : (m == 0x3Eu ? "weekdays" : weekday_list(m));
            }
            const int end_min = std::min(h.o.start_min + h.o.duration_min, 24 * 60);
            parts.push_back(other.title + " (" + when + ", " + hhmm_of(h.o.start_min) + " \u2013 " + hhmm_of(end_min) + ")");
        }
        if (!parts.empty()) {
            overlap = "Overlaps " + parts[0];
            if (parts.size() > 1) overlap += " and " + parts[1];
            if (parts.size() > 2) overlap += " and " + std::to_string(parts.size() - 2) + " more";
            overlap += ".";
        }
    }
    w.ks("overlap", overlap).ks("first_label", short_date(first, today));
    int64_t until = 0;
    w.ks("until_label", parse_day_key(r.until, until) ? short_date(until, today) : std::string());
    w.kn("first_weekday", weekday_of(first));
    w.c();
    return to_j(env, w.str());
}

// The agenda of one calendar day: every block occurrence that runs on it, by start time.
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nOccurrencesOn(JNIEnv* env, jclass, jstring jday) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    int64_t day = 0;
    const int64_t now = now_epoch();
    if (!parse_day_key(from_j(env, jday), day)) day = local_day_of(now);
    const std::string key = day_key(day);
    const auto done_set = g_db.list_task_completions(day_key(day - 1), key);
    struct Row { TaskBlock t; Occurrence o; };
    std::vector<Row> rows;
    for (const auto& t : g_db.list_tasks()) {
        for (const auto& o : occurrences_on(t, day, now)) rows.push_back({t, o});
    }
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.o.start_min < b.o.start_min; });
    JW w;
    w.a();
    for (const auto& r : rows) {
        // A block is done for the logical day its start falls on, as on the desktop
        const std::string logical = day_b(r.o.start_epoch_s);
        const bool done = task_is_repeating(r.t) ? r.t.last_completed_day == logical || done_set.count(r.t.id + "|" + logical) > 0 : r.t.completed;
        w.o().ks("task_id", r.t.id).ks("title", r.t.title).kn("start", r.o.start_min).kn("dur", r.o.duration_min)
            .kb("moved", r.o.moved).ks("series_day", day_key(r.o.series_day)).ks("day", key)
            .kn("bucket", static_cast<int>(r.t.bucket)).kn("strict", static_cast<int>(r.t.strictness))
            .kb("repeating", task_is_repeating(r.t)).kb("done", done)
            .kb("active", g_sched->is_session_task(r.t.id) && day == local_day_of(now)).c();
    }
    w.ca();
    return to_j(env, w.str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nHabits(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    JW w;
    w.a();
    for (const auto& h : g_db.list_habits()) {
        w.o().ks("id", h.id).ks("title", h.title).ks("tiny", h.tiny_action).ks("launch", h.launch_target)
            .kn("trigger", static_cast<int>(h.trigger_type)).ks("spec", h.trigger_spec)
            .kn("bucket", static_cast<int>(h.bucket)).kb("enabled", h.enabled);
        w.k("pad");
        write_pad(w, h.pad);
        w.c();
    }
    w.ca();
    return to_j(env, w.str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nShelves(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    JW w;
    w.a();
    for (const auto& s : g_db.list_shelf_items()) write_shelf(w, s);
    w.ca();
    return to_j(env, w.str());
}

// The rule a tapped app or site is categorized by, or a new one (empty id) that names it.
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nCategoryRuleFor(JNIEnv* env, jclass, jstring jlabel, jboolean is_site) {
    std::lock_guard<std::mutex> lock(g_mu);
    const std::string label = from_j(env, jlabel);
    JW w;
    for (const auto& r : g_db.list_category_rules()) {
        if (!rule_match::names_activity(r.rules, label, is_site == JNI_TRUE)) continue;
        write_category_rule(w, r);
        return to_j(env, w.str());
    }
    CategoryRule fresh{};
    fresh.rules = rule_match::rules_for_activity(label, is_site == JNI_TRUE);
    fresh.category = "Work";
    if (rule_match::has_rules(fresh.rules)) fresh.name = categories::default_name(fresh.rules);
    write_category_rule(w, fresh);
    return to_j(env, w.str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nExits(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    JW w;
    w.a();
    for (const auto& e : g_db.list_emergency_exits(20)) {
        w.o().kn("id", e.id).ks("time", e.timestamp).ks("title", e.task_title).ks("reason", e.justification)
            .kb("repeat", e.escalated).ks("reflection", e.reflection).c();
    }
    w.ca();
    return to_j(env, w.str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nGuardStatus(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    std::string covered;
    if (g_last_fg.at > 0) {
        const auto rules = categories::in_force(g_db.list_category_rules(), settings_locked(now).off_duty);
        covered = categories::coverage(rules, g_last_fg.target, used_map_locked(rules, day_b(now)));
    }
    JW w;
    w.o().kn("cache_size", static_cast<int64_t>(g_cache.size())).kn("hit_rate", g_cache.hit_rate_percent())
        .kn("utility_left", std::max<int64_t>(0, g_utility_until - now))
        .ks("app", g_last_fg.app).ks("label", g_last_fg.label).ks("domain", g_last_fg.domain)
        .ks("covered", covered)
        .kn("age", g_last_fg.at > 0 ? now - g_last_fg.at : -1).c();
    return to_j(env, w.str());
}

// ---------------------------------------------------------------------------------------------
// Blocks, habits, shelves, limits, categories — saves and deletes (one Undo slot, like desktop)
// ---------------------------------------------------------------------------------------------

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nSaveTask(JNIEnv* env, jclass, jstring jjson) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const std::string j = from_j(env, jjson);
    const std::string id = jstr(j, "id");
    TaskBlock t{};
    bool existed = false;
    if (!id.empty()) {
        if (auto ex = g_db.get_task(id)) { t = *ex; existed = true; }
        else t.id = id;
    } else {
        t.id = SqliteStore::generate_id("t");
        t.pad = g_db.load_settings().default_pad;
        t.pad.seed = PadSynth::random_seed();
    }
    const TaskBlock before = t;
    t.title = text::trim_ascii(jstr(j, "title", t.title));
    t.description = text::trim_ascii(jstr(j, "description", t.description));
    t.start_time = jstr(j, "start_time", t.start_time);
    t.duration_minutes = static_cast<int>(std::clamp<int64_t>(jnum(j, "dur", t.duration_minutes), 5, 480));
    t.end_time = SchedulerEngine::compute_end_hhmm(t.start_time, t.duration_minutes);
    t.repeat = read_rule(jobj(j, "repeat"));
    t.scheduled_epoch_s = 0;
    const std::string date = jstr(j, "start_date");
    if (task_is_repeating(t)) {
        t.completed = false;
        t.start_date = date;
        // Days changed on their own stay while their day still belongs to the rule
        std::vector<TaskException> keep;
        for (const auto& x : before.exceptions) {
            int64_t sd = 0;
            if (parse_day_key(x.series_day, sd) && series_has_day(t, sd)) keep.push_back(x);
        }
        t.exceptions = std::move(keep);
    } else {
        t.start_date = date;
        t.exceptions.clear();
        // Rescheduling a finished one-off block makes it due again
        if (existed && (t.start_date != before.start_date || t.start_time != before.start_time)) t.completed = false;
    }
    t.bucket = static_cast<LifeBucket>(std::clamp<int64_t>(jnum(j, "bucket", static_cast<int>(t.bucket)), 0, 2));
    t.strictness = static_cast<Strictness>(std::clamp<int64_t>(jnum(j, "strict", static_cast<int>(t.strictness)), 1, 3));
    t.tiny_action = jstr(j, "tiny", t.tiny_action);
    t.launch_target = jstr(j, "launch", t.launch_target);
    read_steps(j, t);
    if (jhas(j, "allowed")) t.allowed = read_match(jobj(j, "allowed"));
    if (jhas(j, "pad")) t.pad = read_pad(jobj(j, "pad"), t.pad);
    g_db.upsert_task(t);
    if (t.description != before.description) g_cache.forget_context(!t.context_cluster.empty() && t.context_cluster != "general" ? t.context_cluster : t.title, &g_db);
    refresh_session_from_task_locked(t);
    return to_j(env, t.id);
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nDeleteTask(JNIEnv* env, jclass, jstring jid) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const auto t = g_db.get_task(from_j(env, jid));
    if (!t) return;
    // Deleting its block does not end Lockdown early
    if (g_sched->is_session_task(t->id) && !session_is_locked(g_sched->guarded())) {
        g_sched->stop_all(now_epoch(), true);
        save_state_locked();
    }
    g_db.delete_task(t->id);
    g_undo = [copy = *t]() { g_db.upsert_task(copy); };
}

// One day of a repeating block removed; the rest of the series stays.
JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nSkipTaskDay(JNIEnv* env, jclass, jstring jid, jstring jday) {
    std::lock_guard<std::mutex> lock(g_mu);
    const auto t = g_db.get_task(from_j(env, jid));
    if (!t) return;
    const std::string series = from_j(env, jday);
    TaskBlock after = *t;
    std::erase_if(after.exceptions, [&](const TaskException& x) { return x.series_day == series; });
    TaskException skip{};
    skip.series_day = series;
    skip.skipped = true;
    after.exceptions.push_back(skip);
    g_db.upsert_task(after);
    g_undo = [copy = *t]() { g_db.upsert_task(copy); };
}

// One day of a block at another time or date (the desktop's drag with "Only This Day"). Moving
// it back to its usual slot drops the change. Returns the status line for the Undo toast.
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nMoveTaskDay(JNIEnv* env, jclass, jstring jid, jstring jseries, jstring jday, jint start, jint dur) {
    std::lock_guard<std::mutex> lock(g_mu);
    const auto t = g_db.get_task(from_j(env, jid));
    if (!t) return to_j(env, "");
    const std::string series = from_j(env, jseries);
    const std::string day = from_j(env, jday);
    int64_t series_d = 0, day_d = 0;
    if (!parse_day_key(series, series_d) || !parse_day_key(day, day_d)) return to_j(env, "");
    const int64_t today = local_day_of(now_epoch());
    const int st = std::clamp<int>(start, 0, 24 * 60 - 1);
    const int du = std::clamp<int>(dur, 5, 480);
    TaskBlock after = *t;
    std::erase_if(after.exceptions, [&](const TaskException& x) { return x.series_day == series; });
    const int usual = std::max(0, minute_of_day(t->start_time));
    std::string msg;
    if (day_d == series_d && st == usual && du == t->duration_minutes) {
        msg = t->title + " is back to its usual time on " + short_date(series_d, today);
    } else {
        TaskException mv{};
        mv.series_day = series;
        mv.day = day;
        mv.start_time = hhmm_of(st);
        mv.duration_minutes = du;
        after.exceptions.push_back(mv);
        msg = t->title + " moved to " + short_date(day_d, today) + ", " + hhmm_of(st);
    }
    // A one-off block moves as a whole: its date and time are the block
    if (t->repeat.freq == RepeatFreq::None) {
        after.exceptions.clear();
        after.start_date = day;
        after.start_time = hhmm_of(st);
        after.duration_minutes = du;
        after.end_time = SchedulerEngine::compute_end_hhmm(after.start_time, du);
        after.scheduled_epoch_s = 0;
        // Another length alone does not make a finished block due again
        if (after.start_date != t->start_date || after.start_time != t->start_time) after.completed = false;
        msg = t->title + " moved to " + short_date(day_d, today) + ", " + hhmm_of(st);
    }
    g_db.upsert_task(after);
    g_undo = [copy = *t]() { g_db.upsert_task(copy); };
    if (g_sched && g_sched->is_session_task(after.id)) save_state_locked();
    return to_j(env, msg);
}

JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nUndo(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    if (!g_undo) return JNI_FALSE;
    const auto restore = std::move(g_undo);
    g_undo = nullptr;
    restore();
    return JNI_TRUE;
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nSaveHabit(JNIEnv* env, jclass, jstring jjson) {
    std::lock_guard<std::mutex> lock(g_mu);
    const std::string j = from_j(env, jjson);
    const std::string id = jstr(j, "id");
    HabitTrigger h{};
    if (!id.empty()) {
        for (const auto& ex : g_db.list_habits()) if (ex.id == id) { h = ex; break; }
        if (h.id.empty()) h.id = id;
    } else {
        h.id = SqliteStore::generate_id("h");
        h.pad = g_db.load_settings().default_pad;
        h.pad.seed = PadSynth::random_seed();
    }
    h.title = text::trim_ascii(jstr(j, "title", h.title));
    h.tiny_action = jstr(j, "tiny", h.tiny_action);
    h.launch_target = jstr(j, "launch", h.launch_target);
    h.trigger_type = static_cast<TriggerType>(std::clamp<int64_t>(jnum(j, "trigger", static_cast<int>(h.trigger_type)), 0, 5));
    h.trigger_spec = trigger_type_label(h.trigger_type);
    h.strictness = Strictness::L1_Gentle;
    h.bucket = static_cast<LifeBucket>(std::clamp<int64_t>(jnum(j, "bucket", static_cast<int>(h.bucket)), 0, 2));
    h.duration_minutes = 5;
    if (jhas(j, "pad")) h.pad = read_pad(jobj(j, "pad"), h.pad);
    g_db.upsert_habit(h);
    return to_j(env, h.id);
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nDeleteHabit(JNIEnv* env, jclass, jstring jid) {
    std::lock_guard<std::mutex> lock(g_mu);
    const std::string id = from_j(env, jid);
    for (const auto& h : g_db.list_habits()) {
        if (h.id != id) continue;
        g_db.delete_habit(id);
        g_undo = [copy = h]() { g_db.upsert_habit(copy); };
        return;
    }
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nSetHabitEnabled(JNIEnv* env, jclass, jstring jid, jboolean enabled) {
    std::lock_guard<std::mutex> lock(g_mu);
    const std::string id = from_j(env, jid);
    for (auto h : g_db.list_habits()) {
        if (h.id != id) continue;
        h.enabled = (enabled == JNI_TRUE);
        g_db.upsert_habit(h);
        return;
    }
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nSaveShelf(JNIEnv* env, jclass, jstring jjson) {
    std::lock_guard<std::mutex> lock(g_mu);
    const std::string j = from_j(env, jjson);
    const std::string id = jstr(j, "id");
    const int shelf = static_cast<int>(jnum(j, "shelf", 0));
    ShelfItem s{};
    if (!id.empty()) {
        for (const auto& ex : g_db.list_shelf_items()) if (ex.id == id) { s = ex; break; }
        if (s.id.empty()) s.id = id;
    } else {
        s.id = SqliteStore::generate_id("s");
        s.energy_level = (shelf == kWatchShelf) ? "Low" : "Med";
    }
    s.shelf = shelf;
    s.title = text::trim_ascii(jstr(j, "title", s.title));
    s.progress_cursor = jstr(j, "progress", s.progress_cursor);
    s.est_minutes = static_cast<int>(std::clamp<int64_t>(jnum(j, "est", s.est_minutes), 5, 480));
    s.tiny_action = jstr(j, "tiny");
    read_steps(j, s);
    s.launch_target = jstr(j, "launch", s.launch_target);
    if (jhas(j, "due")) s.due_day = jstr(j, "due");
    for (const auto& l : g_db.list_shelves()) if (l.id == shelf && l.bucket != LifeBucket::Work) s.due_day.clear();
    g_db.upsert_shelf_item(s);
    // Whoever set the date knows
    ensure_sched_locked();
    Planner(g_db, *g_sched).mark_due({{s.id, false, {}, {}, {}, 0, s.due_day, {}}}, now_epoch());
    return to_j(env, s.id);
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nDeleteShelf(JNIEnv* env, jclass, jstring jid) {
    std::lock_guard<std::mutex> lock(g_mu);
    const std::string id = from_j(env, jid);
    for (const auto& s : g_db.list_shelf_items()) {
        if (s.id != id) continue;
        g_db.delete_shelf_item(id);
        g_undo = [copy = s]() { g_db.upsert_shelf_item(copy); };
        return;
    }
}

// The user's lists in Personal Shelves, in order: [{"id", "name", "bucket"}]
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nShelfLists(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    JW w;
    w.a();
    for (const auto& s : g_db.list_shelves()) w.o().kn("id", s.id).ks("name", s.name).kn("bucket", static_cast<int>(s.bucket)).c();
    w.ca();
    return to_j(env, w.str());
}

// {"id" (below 0 for a new list), "name", "bucket"} -> {"id", "problem"}
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nSaveShelfList(JNIEnv* env, jclass, jstring jjson) {
    std::lock_guard<std::mutex> lock(g_mu);
    const std::string j = from_j(env, jjson);
    const auto lists = g_db.list_shelves();
    Shelf s{};
    s.id = static_cast<int>(jnum(j, "id", -1));
    s.name = text::trim_ascii(jstr(j, "name"));
    s.bucket = static_cast<LifeBucket>(std::clamp<int64_t>(jnum(j, "bucket", 2), 0, 2));
    const std::string problem = SqliteStore::shelf_name_problem(lists, s.id, s.name);
    const int id = problem.empty() ? g_db.upsert_shelf(s) : -1;
    JW w;
    w.o().kn("id", id).ks("problem", problem).c();
    return to_j(env, w.str());
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nDeleteShelfList(JNIEnv*, jclass, jint id) {
    std::lock_guard<std::mutex> lock(g_mu);
    for (const auto& s : g_db.list_shelves()) {
        if (s.id != id) continue;
        std::vector<ShelfItem> items;
        for (const auto& i : g_db.list_shelf_items()) if (i.shelf == id) items.push_back(i);
        g_db.delete_shelf(id);
        g_undo = [s, items]() {
            g_db.upsert_shelf(s);
            for (const auto& i : items) g_db.upsert_shelf_item(i);
        };
        return;
    }
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nAdvanceShelf(JNIEnv* env, jclass, jstring jid) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const std::string id = from_j(env, jid);
    const std::string cursor = g_db.advance_shelf_progress(id);
    std::string title;
    for (const auto& s : g_db.list_shelf_items()) if (s.id == id) { title = s.title; break; }
    const int64_t now = now_epoch();
    MilestoneEvent m{};
    m.day_bucket = day_b(now);
    m.epoch_s = now;
    m.kind = "shelf_progress";
    m.title = title;
    m.detail = cursor;
    g_db.add_milestone_event(m);
    return to_j(env, cursor);
}

// Match rules while they are edited: the first problem ({"field": "exe"|"title"|"url"|"package"|"",
// "exclude", "set": the combination or -1, "message"}) and, with "preview", what they would have counted and left out over the last
// 7 days. With "whitelist", judged as a block's whitelist; "browsers" lists this phone's browser packages.
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nCheckRules(JNIEnv* env, jclass, jstring jjson) {
    std::lock_guard<std::mutex> lock(g_mu);
    const std::string j = from_j(env, jjson);
    const MatchRules rules = read_match(jobj(j, "rules"));
    const bool whitelist = jbool(j, "whitelist", false);
    RulesProblem prob = whitelist ? rule_match::allowed_problem(rules) : rule_match::problem(rules);
    if (whitelist && prob.message.empty() && !rule_match::has_exclusions(rules)) {
        for (const auto& pkg : rule_match::exe_names(jstr(j, "browsers"))) {
            if (rule_match::lists_app(rules, pkg)) { prob = {MatchKind::Package, false, rule_match::kWholeBrowserProblem}; break; }
        }
    }
    JW w;
    w.o().ks("field", std::string(match_kind_key(prob.field))).kb("exclude", prob.exclude).kn("set", prob.set).ks("message", prob.message);
    if (prob.message.empty() && jbool(j, "preview", false)) {
        const MatchPreview p = rule_match::preview(rules, categories::left_to(g_db.list_category_rules(), rules, {}, recent_windows_locked()), 4);
        const auto rows = [&](const char* key, const std::vector<MatchPreviewRow>& list) {
            w.k(key).a();
            for (const auto& r : list) w.o().ks("text", rule_match::describe(r.kind, r.app, r.text)).kn("sec", r.seconds).c();
            w.ca();
        };
        w.kn("total_sec", p.total_seconds).kn("excluded_sec", p.excluded_seconds);
        rows("rows", p.rows);
        rows("excluded_rows", p.excluded_rows);
    }
    w.c();
    return to_j(env, w.str());
}

// Apps used in the last 7 days, longest first: [{"app", "sec"}]
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nRecentApps(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    JW w;
    w.a();
    for (const auto& a : rule_match::recent_apps(recent_windows_locked())) w.o().ks("app", a.app).kn("sec", a.seconds).c();
    w.ca();
    return to_j(env, w.str());
}

// An app field's text with one app added by its exact name; unchanged when it already lists the app.
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nAddApp(JNIEnv* env, jclass, jstring jtext, jstring japp) {
    const std::string field = from_j(env, jtext);
    const std::string app = from_j(env, japp);
    MatchRules r{};
    const bool exe = !rule_match::rules_for_activity(app, false).exe.empty();
    (exe ? r.exe : r.package) = field;
    rule_match::add_app(r, app);
    return to_j(env, exe ? r.exe : r.package);
}

JNIEXPORT jint JNICALL
Java_com_lucent_app_LucentCore_nSaveCategoryRule(JNIEnv* env, jclass, jstring jjson) {
    std::lock_guard<std::mutex> lock(g_mu);
    const std::string j = from_j(env, jjson);
    CategoryRule r{};
    r.id = jstr(j, "id");
    if (r.id.empty()) r.id = SqliteStore::generate_id("cr");
    r.rules = read_match(jobj(j, "rules"));
    if (!rule_match::problem(r.rules).message.empty()) return 0; // the dialog checks first
    r.name = text::trim_ascii(jstr(j, "name"));
    r.category = text::trim_ascii(jstr(j, "category"));
    const int bucket = static_cast<int>(std::clamp<int64_t>(jnum(j, "bucket", 0), 0, 3));
    r.bucket = categories::bucket_of(bucket);
    // Drift is recognized by its label, in Statistics and by the guard
    if (bucket == 3 || r.category.empty()) r.category = categories::bucket_category(bucket);
    // Minutes a day, 0 to block always; absent or below 0 for no limit
    const int64_t limit = jnum(j, "limit_min", -1);
    if (limit >= 0) {
        r.daily_limit_sec = static_cast<int>(std::min<int64_t>(limit, 600)) * 60;
        r.checkin_every_sec = limit > 0 ? static_cast<int>(std::clamp<int64_t>(jnum(j, "checkin_min", 0), 0, 600)) * 60 : 0;
        r.allow_off_duty = jbool(j, "allow_off_duty", false);
    }
    g_db.upsert_category_rule(r);
    return reclassify_locked();
}

// The Categories tab: rules that pass the search and filters with their last 7 days, the count per
// bucket, today's use of its limit, and what no rule covers. "skip" lists apps kept out of that (home screens, browsers).
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nCategoryView(JNIEnv* env, jclass, jstring jtext, jint bucket, jboolean limited, jint sort, jboolean descending,
                                                    jstring jskip, jboolean fresh) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    static categories::Usage usage; // kept while the user types; guarded by g_mu
    const auto rules = g_db.list_category_rules();
    if (fresh == JNI_TRUE) {
        store_current_locked();
        const auto windows = g_db.list_window_totals(range_buckets(now_epoch(), 7, g_db.load_settings().daily_reset_hour));
        usage = categories::usage(windows, nullptr, rules, rule_match::exe_names(from_j(env, jskip)));
    }
    const categories::View v = categories::view(rules, usage, categories::Query{
        from_j(env, jtext), static_cast<int>(bucket), limited == JNI_TRUE,
        static_cast<categories::Sort>(std::clamp<int>(sort, 0, 2)), descending == JNI_TRUE});
    const auto used = used_map_locked(rules, day_b(now_epoch()));
    JW w;
    w.o().k("rows").a();
    for (const auto& r : v.rows) {
        const auto it = used.find(r.rule.id);
        w.o().kn("seconds", r.seconds).kn("used_sec", it != used.end() ? it->second : 0).k("rule");
        write_category_rule(w, r.rule);
        w.c();
    }
    w.ca().k("counts").a();
    for (const int n : v.counts) w.n(n);
    w.ca().kn("loose_seconds", v.uncategorized_seconds).k("loose").a();
    for (const auto& u : v.uncategorized) w.o().ks("label", u.label).kb("site", u.is_site).kn("seconds", u.seconds).c();
    w.ca().kn("total", static_cast<int64_t>(rules.size())).c();
    return to_j(env, w.str());
}

// One tap on an uncategorized app or site: a new rule for it, with Undo. Returns the message.
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nCategorize(JNIEnv* env, jclass, jstring jlabel, jboolean is_site, jint bucket) {
    std::lock_guard<std::mutex> lock(g_mu);
    CategoryRule r = categories::rule_for_activity(from_j(env, jlabel), is_site == JNI_TRUE, std::clamp<int>(bucket, 0, 3));
    if (!rule_match::has_rules(r.rules)) return to_j(env, "");
    r.id = SqliteStore::generate_id("cr");
    g_db.upsert_category_rule(r);
    reclassify_locked();
    g_undo = [id = r.id]() { g_db.delete_category_rule(id); reclassify_locked(); };
    return to_j(env, r.category);
}

JNIEXPORT jint JNICALL
Java_com_lucent_app_LucentCore_nDeleteCategoryRule(JNIEnv* env, jclass, jstring jid) {
    std::lock_guard<std::mutex> lock(g_mu);
    const std::string id = from_j(env, jid);
    for (const auto& r : g_db.list_category_rules()) {
        if (r.id != id) continue;
        g_db.delete_category_rule(id);
        g_undo = [copy = r]() { g_db.upsert_category_rule(copy); reclassify_locked(); };
        return reclassify_locked();
    }
    return 0;
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nClearAllData(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    g_tracker.finalize_current(now);
    g_guard.finalize_open_span(now);
    g_db.clear_all_user_data();
    g_db.add_default_category_rules();
    g_cache.clear();
    g_sched->stop_all(now, /*log_partial=*/false);
    auto s = g_db.load_settings();
    s.off_duty = false;
    g_db.save_settings(s);
    g_undo = nullptr;
    g_offline_blocked.clear();
    g_ai_inflight.clear();
    g_block_log = BlockLog{};
    g_due.clear();
    g_utility_until = g_break_until = g_closed_until = g_plan_after = 0;
    g_plan_later = 0;
    g_ask_next = false;
    g_missed.clear();
    g_open.clear();
    g_after.clear();
    g_time.reset();
    g_last_fg = LastForeground{};
    save_state_locked();
}

// ---------------------------------------------------------------------------------------------
// The focus session
// ---------------------------------------------------------------------------------------------

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nSession(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    wall_tick_locked(now_epoch());
    JW w;
    write_session(w, g_sched->session());
    return to_j(env, w.str());
}

// Advances the session by the wall-clock time since the last tick and returns any reminders
// that came due, so the open app and the alarm receiver never both show the same one.
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nTick(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const auto r = wall_tick_locked(now_epoch());
    JW w;
    w.o().kb("soft_ended", r.soft_block_ended).k("reminders").raw(hand_out_locked(take_due_locked())).c();
    return to_j(env, w.str());
}

// Reminders that came due during another call, for callers that do not tick.
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nTakeDue(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    return to_j(env, hand_out_locked(take_due_locked()));
}

JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nStartTask(JNIEnv* env, jclass, jstring jid, jboolean tiny) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    wall_tick_locked(now);
    const bool ok = g_sched->start_task(from_j(env, jid), tiny == JNI_TRUE, now);
    if (ok) save_state_locked(); // a day off goes on
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nStartAdHoc(JNIEnv* env, jclass, jstring jjson) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const std::string j = from_j(env, jjson);
    const int64_t now = now_epoch();
    wall_tick_locked(now);
    const auto set = g_db.load_settings();
    const PadConfig pad = jhas(j, "pad") ? read_pad(jobj(j, "pad"), set.default_pad) : set.default_pad;
    const bool ok = g_sched->start_ad_hoc(jstr(j, "title"), jstr(j, "tiny"), jstr(j, "launch"),
                          static_cast<LifeBucket>(std::clamp<int64_t>(jnum(j, "bucket", 0), 0, 3)),
                          static_cast<Strictness>(std::clamp<int64_t>(jnum(j, "strict", 1), 1, 4)),
                          static_cast<int>(std::clamp<int64_t>(jnum(j, "dur", 25), 1, 480)), pad,
                          jbool(j, "tiny5", false), now, jstr(j, "source", "ad_hoc"), jstr(j, "anchor"), jstr(j, "more_steps"));
    if (!ok) return JNI_FALSE;
    save_state_locked();
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nToggleStep(JNIEnv*, jclass, jint index) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    if (index >= 0) g_sched->toggle_step(static_cast<size_t>(index));
    save_state_locked();
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nAddStep(JNIEnv* env, jclass, jstring jtext) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    g_sched->add_step(from_j(env, jtext));
    save_state_locked();
}

// A pasted list as steps: ["…"]
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nSplitList(JNIEnv* env, jclass, jstring jtext) {
    JW w;
    w.a();
    for (const auto& s : checklist::split_list(from_j(env, jtext))) w.s(s);
    w.ca();
    return to_j(env, w.str());
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nResume(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    wall_tick_locked(now_epoch());
    if (!g_sched->session().running) g_sched->resume();
    save_state_locked();
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nExtend(JNIEnv*, jclass, jint mins) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    wall_tick_locked(now_epoch());
    g_sched->extend_minutes(mins);
    save_state_locked();
}

// Adjust Block: the rest of the block becomes a short step; time already spent still counts.
JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nShrink(JNIEnv*, jclass, jint secs) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    wall_tick_locked(now_epoch());
    g_sched->shorten_to(secs);
    save_state_locked();
}

namespace {
// The block completed last goes on from where it was, and nothing asks what is next.
bool undo_complete_locked(int64_t now) {
    if (!g_sched->undo_complete(now)) return false;
    g_ask_next = false;
    save_state_locked();
    return true;
}
} // namespace

// Completes the block and returns the After Block habits it triggers. nUndo() takes it back, unless it was a habit.
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nComplete(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    wall_tick_locked(now);
    g_ask_next = g_ask_next || (g_sched->session().active && !session_is_locked(g_sched->session()) && g_sched->session().source_kind != "habit");
    const auto after = g_sched->complete_block(now);
    g_undo = nullptr;
    if (g_sched->can_undo_complete()) {
        g_undo = []() {
            const int64_t at = now_epoch();
            wall_tick_locked(at); // the time since then is not the block's
            undo_complete_locked(at);
        };
    }
    save_state_locked();
    return to_j(env, hand_out_locked(after));
}

// The block is to do again on the day this start of it falls on; an empty `jday` is today. nUndo() ticks it again.
JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nMarkNotDone(JNIEnv* env, jclass, jstring jid, jstring jday, jint start) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    int64_t day = 0;
    const std::string logical = parse_day_key(from_j(env, jday), day) ? day_b(local_epoch_at(day, start)) : day_b(now);
    const auto mark = g_sched->mark_not_done(from_j(env, jid), logical, now);
    if (!mark) return JNI_FALSE;
    g_undo = [m = *mark]() { g_sched->mark_done_again(m, now_epoch()); };
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nStop(JNIEnv*, jclass, jboolean log_partial) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    wall_tick_locked(now);
    g_sched->stop_active(now, log_partial == JNI_TRUE);
    save_state_locked();
}

// The block was started by accident. Returns the minutes that still count, or -1 when it can no longer be cancelled.
JNIEXPORT jint JNICALL
Java_com_lucent_app_LucentCore_nCancel(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    wall_tick_locked(now);
    const int ran = g_sched->session().elapsed_seconds;
    const bool ok = g_sched->cancel_active(now);
    save_state_locked();
    return ok ? (ran >= 180 ? ran / 60 : 0) : -1;
}

JNIEXPORT jint JNICALL
Java_com_lucent_app_LucentCore_nParkCount(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    return g_sched->count_unfinished_work(now_epoch());
}

// Park & Close: unfinished work waits for tomorrow, the block stops, Off-Duty begins.
JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nPark(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    wall_tick_locked(now);
    g_after.clear();
    g_sched->stop_all(now, /*log_partial=*/true);
    g_sched->park_work(now);
    auto s = settings_locked(now);
    if (!s.off_duty) {
        MilestoneEvent m{};
        m.day_bucket = day_b(now);
        m.epoch_s = now;
        m.kind = "off_duty";
        m.title = "Off-Duty Mode";
        g_db.add_milestone_event(m);
    }
    s.off_duty = true;
    s.off_duty_day = day_b(now);
    g_db.save_settings(s);
    save_state_locked();
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nSuggestion(JNIEnv* env, jclass, jboolean prefer_fun, jint index) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const auto pick = prefer_fun == JNI_TRUE || !g_sched->session().active ? g_sched->pick_free_time_suggestion(static_cast<uint32_t>(index)) : std::nullopt;
    if (!pick) return to_j(env, "");
    JW w;
    write_shelf(w, *pick);
    return to_j(env, w.str());
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nUtilityUnlock(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    g_utility_until = now_epoch() + 1800;
    save_state_locked();
}

// Full Exit: records the reason, ends the block with partial credit, and hands back the
// Helium reflection request when this is not the first exit.
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nEmergencyExit(JNIEnv* env, jclass, jstring jreason) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    wall_tick_locked(now);
    const std::string reason = from_j(env, jreason);
    const auto prior = g_db.list_emergency_exits(20);
    const bool is_repeat = !prior.empty();
    const std::string title = g_sched->guarded().active ? g_sched->guarded().title : "General";
    EmergencyExitRecord rec{};
    rec.timestamp = timestamp_short();
    rec.task_title = title;
    rec.justification = reason;
    rec.escalated = is_repeat;
    const int64_t row = g_db.add_emergency_exit_returning_id(rec);
    g_sched->stop_all(now, /*log_partial=*/true);
    save_state_locked();
    JW w;
    w.o().kn("id", row).kb("repeat", is_repeat)
        .ks("body", is_repeat ? GeminiClient::build_helium_exit_request(title, reason, prior) : std::string()).c();
    return to_j(env, w.str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nSaveExitReflection(JNIEnv* env, jclass, jlong id, jstring jbody) {
    const std::string reflection = GeminiClient::parse_helium_text(from_j(env, jbody));
    std::lock_guard<std::mutex> lock(g_mu);
    if (!reflection.empty() && id > 0) g_db.update_emergency_exit_reflection(id, reflection);
    return to_j(env, reflection);
}

// ---------------------------------------------------------------------------------------------
// Reminders
// ---------------------------------------------------------------------------------------------

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nNextAlarm(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const auto nxt = g_sched->next_scheduled_reminder(now_epoch());
    if (!nxt) return to_j(env, "");
    JW w;
    write_reminder(w, *nxt);
    return to_j(env, w.str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nFireAnchor(JNIEnv* env, jclass, jint trigger) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    if (g_closed_until > now_epoch()) return to_j(env, "[]");
    return to_j(env, hand_out_locked(g_sched->fire_anchor_event(static_cast<TriggerType>(trigger), now_epoch())));
}

// A reminder was answered, or its block started some other way: it does not come back.
JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nAnswered(JNIEnv* env, jclass, jstring jsource, jboolean habit) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const std::string id = from_j(env, jsource);
    const auto same = [&](const ReminderEvent& e) { return e.source_id == id && e.is_habit == (habit == JNI_TRUE); };
    if (std::erase_if(g_open, same) + std::erase_if(g_missed, same) > 0) save_state_locked();
}

// A habit whose 15 minutes of delay are over. False when that was more than an hour ago: it joins what was missed.
JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nHabitBack(JNIEnv* env, jclass, jstring jsource, jlong at, jint minutes, jstring janchor) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    auto evs = g_sched->reminders_from_text("h\t" + from_j(env, jsource) + "\t" + std::to_string(at) + "\t" + std::to_string(minutes) + "\t" + from_j(env, janchor));
    if (evs.empty()) return JNI_FALSE; // deleted or turned off since
    const bool now_due = now_epoch() - at <= 3600;
    if (now_due) add_once(g_open, std::move(evs.front()));
    else add_missed(std::move(evs.front()));
    save_state_locked();
    return now_due ? JNI_TRUE : JNI_FALSE;
}

// The strict block a reminder has to wait for or end: {"title", "min"}, or empty. "over": a block waits to be told
// whether it was finished, which comes first.
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nBusy(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    wall_tick_locked(now_epoch());
    const ActiveSession& s = g_sched->guarded();
    const bool over = g_sched->session().active && g_sched->session().soft_ended;
    if (!over && !session_is_strict(s)) return to_j(env, "");
    JW w;
    w.o().ks("title", s.title).kn("min", std::max(1, (s.remaining_seconds + 59) / 60)).kb("over", over).c();
    return to_j(env, w.str());
}

// After This Block: the block or habit starts by itself once the running one is over and answered.
JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nAfterThis(JNIEnv* env, jclass, jstring jsource, jboolean habit) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const std::string id = from_j(env, jsource);
    for (auto* list : {&g_open, &g_missed}) {
        for (const auto& e : *list) {
            if (e.source_id == id && e.is_habit == (habit == JNI_TRUE)) { add_once(g_after, e); break; }
        }
        std::erase_if(*list, [&](const ReminderEvent& e) { return e.source_id == id && e.is_habit == (habit == JNI_TRUE); });
    }
    save_state_locked();
}

// Start Now on a reminder: ends whatever runs, also in Lockdown.
JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nStartTaskNow(JNIEnv* env, jclass, jstring jid) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    wall_tick_locked(now);
    const bool ok = g_sched->start_task(from_j(env, jid), /*tiny_5min=*/false, now, /*over_strict=*/true);
    if (ok) save_state_locked();
    return ok ? JNI_TRUE : JNI_FALSE;
}

// Reminders due now plus recent ones missed while the phone slept (<= 60 min); older misses
// are kept for one card (nOffer), the same catch-up the desktop runs at startup.
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nCollectDue(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    auto r = wall_tick_locked(now);
    JW w;
    w.o().kb("soft_ended", r.soft_block_ended).k("reminders").raw(hand_out_locked(take_due_locked())).c();
    return to_j(env, w.str());
}

// Delay 15 min: only today's start moves (a repeating block keeps its other days).
JNIEXPORT jint JNICALL
Java_com_lucent_app_LucentCore_nSnoozeTask(JNIEnv* env, jclass, jstring jid) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const std::string id = from_j(env, jid);
    const int64_t now = now_epoch();
    const auto t = g_sched->delay_task(id, 15, now);
    return t ? t->snooze_count : 0;
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nSightline(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    return to_j(env, g_sched->build_sightline_cue(now_epoch(), /*off_duty=*/false));
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nNextLabel(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    const auto nxt = g_sched->next_scheduled_reminder(now);
    if (!nxt) return to_j(env, "");
    const int64_t today = local_day_of(now);
    const int64_t day = local_day_of(nxt->fire_epoch_s);
    const int start = static_cast<int>((nxt->fire_epoch_s - local_epoch_at(day, 0)) / 60);
    const std::string when = (day == today) ? hhmm_of(start) : date_at(day, start, today);
    return to_j(env, "Next: " + nxt->title + " at " + when);
}

// ---------------------------------------------------------------------------------------------
// Guard: live samples from the accessibility service, the rule tester, Gemini and appeals
// ---------------------------------------------------------------------------------------------

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nGuardSample(JNIEnv* env, jclass, jstring jjson) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const std::string j = from_j(env, jjson);
    const int64_t now = now_epoch();
    wall_tick_locked(now);
    const std::string day = day_b(now);
    const auto set = settings_locked(now);
    g_cache.expire_once(g_sched->guarded(), day, &g_db);
    const bool afk = jbool(j, "afk", false);
    // Lucent itself, the system UI and the home screen are tracked but never judged or blocked
    const bool system_app = jbool(j, "system", false);
    const bool browser = jbool(j, "browser", false);
    const bool ai_enabled = jbool(j, "ai", false);
    const std::string app = jstr(j, "app");
    const std::string label = jstr(j, "label");
    const std::string title = jstr(j, "title");
    const std::string url = jstr(j, "url");
    const std::string domain = ActivityTracker::extract_domain_from_url(url);

    // Offline blocks belong to the running focus block only
    if (!g_sched->session().active) {
        g_offline_blocked.clear();
        g_cache.forget_uncertain();
    }

    if (set.activity_tracking_enabled) {
        ActivitySample sample{};
        sample.now_epoch_s = now;
        sample.day_bucket = day;
        sample.app_exe = app;
        sample.window_title = title;
        sample.domain = domain;
        sample.url = url;
        sample.is_afk = afk;
        if (auto fin = g_tracker.on_sample(sample, g_db.list_category_rules())) {
            ActivityEvent ev = *fin;
            g_db.upsert_activity_event(ev);
        }
    }

    GuardTarget tgt{};
    tgt.app_exe = browser ? "browser" : app;
    tgt.window_title = title;
    tgt.domain = domain;
    tgt.url = url;
    tgt.package = app;

    const auto rules = categories::in_force(g_db.list_category_rules(), set.off_duty);
    const bool judged = !afk && !system_app;
    const auto hit = judged ? GuardEngine::find_matching_service(rules, tgt) : std::nullopt;
    const CategoryRule* matched = hit ? &hit->service : nullptr;
    const auto used = used_map_locked(rules, day);
    const bool util_open = g_utility_until > now;
    const GuardDecision dec = !judged
        ? GuardDecision{}
        : GuardEngine::evaluate(tgt, g_sched->guarded(), rules, used, g_cache, util_open, &g_offline_blocked);

    if (dec.source == "helium" && GuardEngine::list_approval(g_db, g_cache, g_sched->guarded(), tgt)) {
        if (const auto t = g_db.get_task(g_sched->guarded().task_id)) g_sched->guarded().allowed = t->allowed;
        save_state_locked();
    }

    const bool exempt_span = dec.source == "task-whitelist";
    int checkin_mark = 0;
    if (set.guard_enforcement_enabled && matched && !exempt_span && GuardEngine::allowed_within_limit(dec)) {
        checkin_mark = g_checkins.due(*matched, dec.quota_used_sec, day);
    }
    if (auto fin = g_guard.tick_usage_span(now, day, g_db.device_id(), checkin_mark > 0 ? std::nullopt : hit, app, afk, exempt_span)) {
        g_db.add_usage_span(*fin);
    }
    if (now - g_last_flush >= 30) flush_locked(now, false);

    const std::string target_label = !dec.matched_service_name.empty() ? dec.matched_service_name
                                   : (!domain.empty() ? domain : (!label.empty() ? label : app));
    if (judged) { // Categories shows the last real app, not Lucent itself
        g_last_fg.app = app;
        g_last_fg.label = label;
        g_last_fg.domain = domain;
        g_last_fg.target = tgt;
        g_last_fg.at = now;
    }

    JW w;
    w.o();
    w.k("ai");
    if (set.guard_enforcement_enabled && ai_enabled && dec.needs_ai_check && judged) {
        JW aw;
        if (!ai_request_locked(aw, tgt, now).empty()) w.raw(aw.str());
        else w.null();
    } else {
        w.null();
    }
    GuardPrompt prompt{};
    std::string action = "none";
    if (checkin_mark > 0) {
        action = "checkin";
        prompt = GuardEngine::checkin_prompt(*matched, dec.quota_used_sec);
        w.ks("service_id", matched->id).kn("mark", checkin_mark);
    } else if (set.guard_enforcement_enabled && judged && dec.verdict == GuardVerdict::Block) {
        action = "block";
        if (set.activity_tracking_enabled && g_block_log.is_new(dec.cache_target + "|" + dec.source, now)) {
            const auto& s = g_sched->guarded();
            g_db.add_block_record(BlockRecord{0, day, now, app, target_label, !url.empty() ? url : title, dec.source, dec.reason,
                                              s.active ? s.title : std::string()});
        }
        prompt = GuardEngine::block_prompt(dec, target_label, g_sched->guarded(), matched ? matched->checkin_every_sec : 0, "");
    }
    const std::string ctx = GuardEngine::session_context_cluster(g_sched->guarded());
    w.ks("action", action).ks("source", dec.source).ks("reason", dec.reason).ks("label", target_label)
        .ks("context", ctx)
        .ks("cache_target", !dec.cache_target.empty() ? dec.cache_target
                                                      : GuardEngine::build_cache_target(GuardEngine::enrich_target(tgt)))
        .ks("task_id", g_sched->guarded().task_id).ks("domain", domain);
    w.k("prompt").o().ks("title", prompt.title).ks("meta", prompt.meta).ks("message", prompt.message)
        .kn("used", prompt.meter_used_sec).kn("limit", prompt.meter_limit_sec).kn("step", prompt.meter_step_sec).c();
    w.c();
    return to_j(env, w.str());
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nGuardFlush(JNIEnv*, jclass, jboolean finalize) {
    std::lock_guard<std::mutex> lock(g_mu);
    flush_locked(now_epoch(), finalize == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nCheckinAck(JNIEnv* env, jclass, jstring jsvc, jint mark) {
    std::lock_guard<std::mutex> lock(g_mu);
    g_checkins.acknowledge(from_j(env, jsvc), mark);
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nAllowOnce(JNIEnv* env, jclass, jstring jctx, jstring jtarget) {
    std::lock_guard<std::mutex> lock(g_mu);
    const std::string target = from_j(env, jtarget);
    if (target.empty()) return;
    g_cache.pin_allow(from_j(env, jctx), target, "cache", 1.0f, &g_db);
}

// A finished Tier 3 check. An empty body is a failure: the target blocks (in memory only) until
// a later check reaches Gemini; the in-flight time stays, so retries wait out the 30 s throttle.
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nApplyTier3(JNIEnv* env, jclass, jstring jreq, jstring jbody) {
    const std::string req = from_j(env, jreq);
    const std::string body = from_j(env, jbody);
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const std::string ctx = jstr(req, "context");
    const std::string target_key = jstr(req, "target_key");
    const std::string norm = jstr(req, "norm");
    JW w;
    if (body.empty() || !GeminiClient::is_valid_decision_response(body)) {
        if (g_sched->session().active) g_offline_blocked.insert(norm);
        w.o().kb("ok", false).kb("allowed", false).ks("text", "Offline \u2014 blocked until Gemini is reachable").c();
        return to_j(env, w.str());
    }
    const GuardEntry ge = GuardEngine::resolve_tier3_entry(GeminiClient::parse_guard_decision_response(ctx, target_key, body));
    g_cache.put(ge, &g_db);
    g_offline_blocked.erase(norm);
    g_ai_inflight.erase(norm);
    const bool allowed = ge.verdict == GuardVerdict::Allow;
    w.o().kb("ok", true).kb("allowed", allowed)
        .ks("text", std::string(allowed ? "Allowed by " : "Blocked by ") + ge.source + " (" +
                        std::to_string(static_cast<int>(ge.confidence * 100.0f)) + "%)").c();
    return to_j(env, w.str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nAppealRequest(JNIEnv* env, jclass, jstring jjson) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const std::string j = from_j(env, jjson);
    const std::string ctx_in = jstr(j, "context");
    const std::string ctx = ctx_in.empty() ? GuardEngine::session_context_cluster(g_sched->guarded()) : ctx_in;
    const std::string url = jstr(j, "url"), title = jstr(j, "title"), domain = jstr(j, "domain"), app = jstr(j, "app");
    const std::string target_desc = !url.empty()
        ? (url + (title.empty() ? "" : (" (" + title + ")")))
        : (!domain.empty() ? (domain + " - " + title) : (app + " - " + title));
    const std::string rebuttal = "Target: " + target_desc + ". User reason: " + jstr(j, "reason");
    return to_j(env, GeminiClient::build_helium_appeal_request(ctx, g_sched->guarded().description, g_sched->guarded().tiny_action, rebuttal, 0.50f, jbool(j, "always", false)));
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nApplyAppeal(JNIEnv* env, jclass, jstring jjson, jstring jbody) {
    const std::string j = from_j(env, jjson);
    const std::string body = from_j(env, jbody);
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    JW w;
    if (body.empty()) {
        w.o().kb("network", false).kb("approved", false).c();
        return to_j(env, w.str());
    }
    const auto vr = GeminiClient::parse_verification_response(body, true);
    if (!vr.passed) {
        w.o().kb("network", true).kb("approved", false).ks("reason", vr.reasoning).c();
        return to_j(env, w.str());
    }
    GuardTarget tgt{};
    tgt.app_exe = jstr(j, "app");
    tgt.domain = jstr(j, "domain");
    tgt.url = jstr(j, "url");
    tgt.window_title = jstr(j, "title");
    const std::string task_in = jstr(j, "task_id");
    const std::string task_id = task_in.empty() ? g_sched->guarded().task_id : task_in;
    // Never more than was asked. For good, it joins the task's allowed apps and sites; otherwise the app is pinned,
    // whatever its window shows. Of a website, only this page either way.
    const bool asked = jbool(j, "always", false), always = asked && vr.always;
    bool whitelisted = false;
    if (always && g_db.allow_for_task(task_id, tgt)) {
        whitelisted = true;
        if (auto updated = g_db.get_task(task_id); updated && g_sched->is_session_task(task_id)) {
            g_sched->guarded().allowed = updated->allowed;
            save_state_locked();
        }
    }
    const std::string cache_target = jstr(j, "cache_target");
    const int64_t now = now_epoch();
    const auto& s = g_sched->guarded();
    if (!whitelisted) g_cache.pin_allow(jstr(j, "context"), GuardEngine::appeal_target(tgt, cache_target), "helium", 0.94f, &g_db,
                                        always ? std::string() : GuardEngine::once_scope(s, day_b(now)));
    w.o().kb("network", true).kb("approved", true).kb("always", always).kb("less", asked && !always).ks("reason", vr.reasoning)
        .kb("in_block", s.active).kb("whitelisted", whitelisted).kb("page", GuardEngine::is_web_target(tgt)).ks("app", tgt.app_exe).c();
    return to_j(env, w.str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nGeminiEndpoints(JNIEnv* env, jclass) {
    JW w;
    w.o().ks("decisions", GeminiClient::decisions_endpoint()).ks("helium", GeminiClient::helium_endpoint()).c();
    return to_j(env, w.str());
}

// ---------------------------------------------------------------------------------------------
// Statistics
// ---------------------------------------------------------------------------------------------

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nProgress(JNIEnv* env, jclass, jint range_days) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const auto ps = progress_locked(now_epoch(), range_days);
    JW w;
    w.o().kn("focus", ps.focus_seconds).kn("blocks", ps.completed_blocks).kn("partial", ps.partial_sessions)
        .kn("tiny_starts", ps.tiny_starts).kn("breakthroughs", ps.tiny_breakthroughs)
        .kn("breakthrough_sec", ps.tiny_breakthrough_seconds).kn("window", ps.consistency_window_days)
        .kn("target_pct", ps.consistency_target_pct).kn("qualified", ps.qualified_days).kn("light", ps.light_days)
        .kn("consistency_pct", ps.consistency_pct).kb("goal_met", ps.goal_met).kn("intentional", ps.intentional_pct)
        .kn("work", ps.work_seconds).kn("hobby", ps.hobby_seconds).kn("fun", ps.fun_seconds)
        .kn("drift", ps.drift_seconds).kn("prior_drift", ps.prior_drift_seconds)
        .kn("quota_days", ps.quota_tracked_days).kn("quota_within", ps.quota_within_days)
        .kn("habits", ps.habits_done).ks("top_anchor", ps.top_habit_anchor).kn("shelf", ps.shelf_advances)
        .kn("off_duty", ps.off_duty_evenings).ks("best_window", ps.best_focus_window)
        .kn("best_window_pct", ps.best_focus_window_pct);
    w.k("rolling").a();
    for (const auto& p : ps.rolling_days) write_point(w, p);
    w.ca();
    w.k("daily").a();
    for (const auto& p : ps.daily) write_point(w, p);
    w.ca();
    w.k("recent").a();
    for (const auto& s : ps.recent_wins) {
        w.o().ks("title", s.title).kn("bucket", static_cast<int>(s.bucket)).kn("dur", s.duration_sec)
            .kb("completed", s.completed).kb("tiny", s.tiny_mode).kb("extended", s.extended_from_tiny)
            .kn("ended", s.ended_epoch_s).c();
    }
    w.ca();
    w.c();
    return to_j(env, w.str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nActivity(JNIEnv* env, jclass, jint range_days, jstring jfilter) {
    const std::string filter = from_j(env, jfilter);
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    const auto as = activity_locked(now, range_days, filter);
    JW w;
    w.o().kn("active", as.active_seconds).kn("afk", as.afk_seconds).kn("work", as.work_seconds)
        .kn("hobby", as.hobby_seconds).kn("fun", as.fun_seconds).kn("drift", as.drift_seconds);
    w.k("categories").a();
    for (const auto& c : as.categories) {
        w.o().ks("category", c.category).kn("bucket", static_cast<int>(c.bucket)).kn("seconds", c.seconds).c();
    }
    w.ca();
    w.k("apps");
    write_item_totals(w, as.top_apps);
    w.k("domains");
    write_item_totals(w, as.top_domains);
    // The timeline is drawn as a strip; the newest 800 intervals are plenty for it
    w.k("timeline").a();
    const size_t from = as.timeline.size() > 800 ? as.timeline.size() - 800 : 0;
    for (size_t i = from; i < as.timeline.size(); ++i) {
        const auto& e = as.timeline[i];
        w.o().kn("start", e.start_epoch_s).kn("end", e.end_epoch_s).kn("bucket", static_cast<int>(e.bucket))
            .ks("category", e.category).kb("afk", e.is_afk).c();
    }
    w.ca();
    w.kn("now", now);
    w.c();
    return to_j(env, w.str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nDigest(JNIEnv* env, jclass, jint range_days) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    const auto ps = progress_locked(now, range_days);
    const auto as = activity_locked(now, range_days, "");
    const auto tasks = g_db.list_tasks();
    const auto exits = g_db.list_emergency_exits(20);
    const char* range_lbl = range_days == 1 ? "Today" : (range_days == 7 ? "7 Days" : (range_days == 30 ? "30 Days" : "All"));

    std::ostringstream oss;
    oss << "# Lucent AI Coach Digest\n"
        << "> Review my adherence, app & website activity, quota usage, emergency exits, and focus patterns. Suggest schedule tweaks or flag overwork.\n\n";
    oss << "## Productivity & Progress (" << range_lbl << ")\n"
        << "- Consistency: " << ps.qualified_days << " of " << ps.consistency_window_days << " days (" << ps.consistency_pct << "%";
    if (ps.consistency_target_pct > 0) {
        oss << ", target " << ps.consistency_target_pct << "%";
        if (ps.goal_met) oss << ", goal met";
    }
    oss << ")\n- Focus time (" << range_lbl << "): " << (ps.focus_seconds / 60) << " min | Completed blocks: " << ps.completed_blocks;
    if (ps.partial_sessions > 0) oss << " | Partial sessions: " << ps.partial_sessions;
    if (ps.tiny_starts > 0) {
        oss << " | 5-min starts: " << ps.tiny_starts;
        if (ps.tiny_breakthroughs > 0) {
            oss << " (" << ps.tiny_breakthroughs << " breakthroughs, " << (ps.tiny_breakthrough_seconds / 60) << " min)";
        }
    }
    oss << "\n";
    if (ps.intentional_pct >= 0) oss << "- Intentional time (Work + Hobby + Fun vs Drift): " << ps.intentional_pct << "%\n";
    if (ps.quota_tracked_days > 0) {
        oss << "- Days within limits: " << ps.quota_within_days << " of " << ps.quota_tracked_days << " days\n";
    }
    if (!ps.best_focus_window.empty()) {
        oss << "- Peak focus window: " << ps.best_focus_window << " (" << ps.best_focus_window_pct << "% of focus/work/hobby)\n";
    }
    if (ps.habits_done > 0 || ps.shelf_advances > 0 || ps.off_duty_evenings > 0) {
        oss << "- Milestones: " << ps.habits_done << " habits";
        if (!ps.top_habit_anchor.empty()) oss << " (top anchor: " << ps.top_habit_anchor << ")";
        oss << ", " << ps.shelf_advances << " shelf advances, " << ps.off_duty_evenings << " Off-Duty evenings\n";
    }
    oss << "\n## Activity Breakdown (Android)\n"
        << "- Active time: " << (as.active_seconds / 60) << " min | Work: " << (as.work_seconds / 60)
        << " min | Hobby: " << (as.hobby_seconds / 60) << " min | Fun: " << (as.fun_seconds / 60)
        << " min | Mindless Drift: " << (as.drift_seconds / 60) << " min | Away: " << (as.afk_seconds / 60) << " min\n";
    const auto list_top = [&oss](const char* name, const std::vector<ActivityItemTotal>& items) {
        if (items.empty()) return;
        oss << "- " << name << ": ";
        for (size_t i = 0; i < std::min<size_t>(5, items.size()); ++i) {
            if (i) oss << ", ";
            oss << items[i].label << " (" << (items[i].seconds / 60) << "m)";
        }
        oss << "\n";
    };
    list_top("Top Apps", as.top_apps);
    list_top("Top Websites", as.top_domains);
    if (const auto blocked = g_db.list_block_records(range_buckets(now, range_days, g_db.load_settings().daily_reset_hour), 10);
        !blocked.empty()) {
        oss << "\n## Blocked Apps & Websites (" << range_lbl << ")\n";
        for (const auto& b : blocked) oss << "- " << b.target << ": " << b.reason << "\n";
    }
    oss << "\n## Scheduled Blocks (" << tasks.size() << ")\n";
    oss << g_sched->blocks_digest(now);
    oss << "\n## Emergency Exits (" << exits.size() << ")\n";
    if (exits.empty()) {
        oss << "- None recorded.\n";
    } else {
        for (const auto& ex : exits) {
            oss << "- " << ex.timestamp << " " << ex.task_title << ": \"" << ex.justification << "\"\n";
            if (!ex.reflection.empty()) oss << "  - Reflection: " << ex.reflection << "\n";
        }
    }
    return to_j(env, oss.str());
}

// Sample activity for QA screenshots; only ever written to the in-memory QA database.
JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nQaActivity(JNIEnv* env, jclass, jstring japp, jstring jtitle, jstring jurl, jlong start, jint seconds) {
    std::lock_guard<std::mutex> lock(g_mu);
    if (!g_state_path.empty() || seconds <= 0) return;
    ActivityEvent ev{};
    ev.app_exe = from_j(env, japp);
    ev.window_title = from_j(env, jtitle);
    ev.url = from_j(env, jurl);
    ev.domain = ActivityTracker::extract_domain_from_url(ev.url);
    ev.start_epoch_s = start;
    ev.end_epoch_s = start + seconds;
    ev.day_bucket = SqliteStore::compute_day_bucket(start, g_db.load_settings().daily_reset_hour);
    const auto cls = ActivityTracker::classify(ev.app_exe, ev.window_title, ev.domain, ev.url, false, g_db.list_category_rules());
    ev.category = cls.category;
    ev.bucket = cls.bucket;
    g_db.insert_activity_events_bulk({ev});
}

} // extern "C"

#include "lucent_plan.inl"
