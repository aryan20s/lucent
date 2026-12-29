#pragma once

#include "lucent/checklist.hpp"
#include "lucent/recurrence.hpp"
#include "lucent/sqlite_store.hpp"
#include "lucent/types.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace lucent {

struct SightlineStatus {
    bool should_show = false;
    bool is_active = false;
    bool is_running = false;
    std::string title;
    std::string timing;
};

struct ActiveSession {
    bool active = false;
    bool running = false;
    bool tiny_mode = false;          // "5 min" entry floor
    bool extended_from_tiny = false; // Started in 5-min mode and extended into flow
    bool soft_ended = false;         // Hit 00:00 -> awaiting [Extend 15 min] or [Complete Block]
    std::string task_id;
    std::string source_kind = "block"; // block | habit | shelf | ad_hoc
    std::string habit_anchor;          // Trigger label when started from a habit reminder
    std::string title;
    std::string context_cluster;       // Clean task title/cluster (without " (5 min)" suffix) for cache & Guard
    std::string description;           // the task's, for Tier 3 and Tier 4
    std::string tiny_action;           // the step to do now: follows the checklist
    std::vector<ChecklistItem> checklist; // the task's steps with this block's ticks
    std::string pickup;                // the next step noted when pausing; gone with the session
    std::string launch_target;
    MatchRules allowed;                // Per-block whitelist synced from TaskBlock::allowed
    LifeBucket bucket = LifeBucket::Work;
    Strictness strictness = Strictness::L1_Gentle;
    PadConfig pad{};
    int total_seconds = 0;
    int remaining_seconds = 0;
    int elapsed_seconds = 0;
    int64_t started_epoch_s = 0;
    std::string used_start;            // the scheduled start this block used up early; cancelling gives it back
    // Pausing, see PauseState. All 0 while a block runs its first stretch.
    int pauses_used = 0;
    int64_t paused_at = 0;             // when the pause it is in began
    int64_t pause_until = 0;           // when that pause's time is over: from then on it only waits to be resumed
    int64_t pause_again_at = 0;        // when it may be paused again
};

// A Focused or Lockdown block whose time is not up yet: nothing else may take its place.
inline bool session_is_strict(const ActiveSession& s) noexcept {
    return s.active && !s.soft_ended &&
           (s.strictness == Strictness::L2_Focused || s.strictness == Strictness::L3_Lockdown);
}
// A Lockdown block whose time is not up yet: after its first minute only Emergency Exit ends it early.
inline bool session_is_locked(const ActiveSession& s) noexcept {
    return session_is_strict(s) && s.strictness == Strictness::L3_Lockdown;
}
// A block started by accident can be cancelled: a Gentle one at any time, a strict one in its first minute,
// so that cancelling is no way around Emergency Exit.
inline constexpr int kCancelStrictSec = 60;
inline bool session_can_cancel(const ActiveSession& s) noexcept {
    return s.active && !s.soft_ended && (!session_is_strict(s) || s.elapsed_seconds < kCancelStrictSec);
}
// A pause lasts 15 minutes at most, a block has one for every 10 minutes of its length, and the next one opens
// when it has run for as long as the last one took.
inline constexpr int kMaxPauseMinutes = 15;
inline constexpr int kPauseEverySec = 600;
struct PauseState {
    bool can = false;     // it may be paused now
    int left = 0;         // pauses it still has
    int64_t wait_sec = 0; // until the next one opens
};
inline PauseState pause_state(const ActiveSession& s, int64_t now_epoch_s) noexcept {
    PauseState p{};
    if (!s.active || s.soft_ended || session_is_locked(s)) return p;
    // What has run and what is left: shortening a block never takes back the time already spent on it
    p.left = std::max(0, std::max(1, (s.elapsed_seconds + s.remaining_seconds) / kPauseEverySec) - s.pauses_used);
    p.wait_sec = std::max<int64_t>(0, s.pause_again_at - now_epoch_s);
    p.can = s.running && p.left > 0 && p.wait_sec == 0;
    return p;
}
// "Pause (2 left)", "Pause in 8 min" or "No Pauses Left": the button of a running block.
std::string pause_label(const PauseState& p);
// Why it cannot be paused now, or empty.
std::string pause_problem(const ActiveSession& s, int64_t now_epoch_s);

// The time a pause was given. After it the block still waits, but what it blocks is blocked again.
inline bool session_on_pause(const ActiveSession& s) noexcept {
    return s.active && !s.running && !s.soft_ended && s.pause_until > 0;
}
// Whether the guard judges apps and sites for `s`: Lockdown always, a Focused Work block except in a pause.
inline bool session_guards(const ActiveSession& s) noexcept {
    return session_is_locked(s) || (session_is_strict(s) && !session_on_pause(s) && s.bucket == LifeBucket::Work);
}

// A Focused Hobby or Fun block keeps Mindless Drift out and judges nothing else: its title seldom says what
// belongs to it.
inline bool session_guards_drift(const ActiveSession& s) noexcept {
    return !session_guards(s) && session_is_strict(s) && !session_on_pause(s);
}

// Quitting for an hour works twice a day, and once when a daily limit is reached.
inline constexpr int kHourQuitsPerDay = 2;
inline constexpr int kHourQuitsAtLimit = 1;
// Work a day needs before Park & Close is free, and how long a day off can be given back.
inline constexpr int kParkWorkSec = 15 * 60;
inline constexpr int kDayOffBackSec = 10 * 60;
inline int hour_quits_left(const AppSettings& s, const std::string& today_bucket, int per_day = kHourQuitsPerDay) {
    return s.quit_day == today_bucket ? std::max(0, per_day - s.quit_hours) : per_day;
}
inline void count_hour_quit(AppSettings& s, const std::string& today_bucket) {
    s.quit_hours = s.quit_day == today_bucket ? s.quit_hours + 1 : 1;
    s.quit_day = today_bucket;
}

// Off-Duty lasts until the daily reset. True when it was over: the caller saves the settings.
inline bool end_off_duty_if_over(AppSettings& s, const std::string& today_bucket) {
    if (!s.off_duty || s.off_duty_day == today_bucket) return false;
    s.off_duty = false;
    return true;
}

struct SchedulerTickResult {
    bool soft_block_ended = false;
    std::vector<ReminderEvent> fired_reminders;
};

struct MissedRemindersResult {
    std::vector<ReminderEvent> fire_now;             // Missed within recent_window_sec (e.g. 60m) -> show overlay now
    std::vector<std::string> stale_carryover_titles; // Missed >60m ago or yesterday -> calm carryover, no popup spam
    std::vector<ReminderEvent> stale;                // the same blocks of today, and habits missed as long ago, by time
};

struct PowerResumeResult {
    bool paused_short_sleep = false;
    bool closed_stale_session = false;
    MissedRemindersResult missed{};
};

// Cross-platform Phase 1 Scheduler, Active Timer, Event-Anchored Habit Triggers,
// Ambient Sightline Cue Builder, and Free-Time Suggestion Picker.
class SchedulerEngine {
public:
    // reset_hour_local: the local hour a "day" rolls over (AppSettings::daily_reset_hour). Every
    // day-bucket decision below uses it, so callers never pass it per call and can't disagree.
    explicit SchedulerEngine(SqliteStore& store, int reset_hour_local = 4);
    void set_reset_hour(int reset_hour_local) noexcept { reset_hour_ = reset_hour_local; }
    int reset_hour() const noexcept { return reset_hour_; }
    // Logical day bucket for `epoch_s` under this scheduler's reset hour.
    std::string day_bucket(int64_t epoch_s) const;

    // Starts the block marked active in SQLite afresh, at its full length. Only for callers that keep
    // the time already run themselves (Android's state file); everyone else uses restore_session().
    void sync_from_store(int64_t now_epoch_s);

    // Startup: continues the saved session with the time it had left. Time while Lucent was closed is
    // not counted; as after sleep, 15 minutes of it or a daily reset ends the block, crediting the time
    // it ran. A block marked active without a saved session is ended: how long it ran is unknown.
    bool restore_session(int64_t now_epoch_s);
    // Saves the session for restore_session(). Without `force` it writes only when something other
    // than the running clock changed, so it can be called every second.
    void save_session(int64_t now_epoch_s, bool force = false);

    // Active block controls. Starting a block uses up its start for the day (a one-off block's
    // only start), early or late: that start passes without a reminder, and is not reported as
    // missed, even if the block is stopped first. A repeating block's later days stay pending.
    // Starting the block that is already the current session keeps its timer (returns true).
    // Both starts return false and change nothing while a strict block runs (session_is_strict): it
    // has to be ended first. Any other session they replace is logged with the time it ran.
    bool start_task(const std::string& task_id, bool tiny_5min, int64_t now_epoch_s);
    // True while `task_id` is the block of the current session (running, paused or at 00:00).
    bool is_session_task(const std::string& task_id) const noexcept;
    bool start_ad_hoc(const std::string& title, const std::string& tiny_action,
                      const std::string& launch_target, LifeBucket bucket,
                      Strictness strictness, int duration_minutes,
                      const PadConfig& pad, bool tiny_5min, int64_t now_epoch_s,
                      const std::string& source_kind = "ad_hoc",
                      const std::string& habit_anchor = "",
                      const std::string& more_steps = "");
    // The checklist of the running block. Ticks and added lines are gone when it ends.
    void toggle_step(size_t index);
    void add_step(const std::string& text);
    void refresh_steps(const TaskBlock& t); // the task was edited: ticks stay with their step
    // Stops the clock without using up a pause (the computer slept). False: a Lockdown block does not pause.
    bool pause() noexcept;
    // A pause the user asked for, of up to kMaxPauseMinutes. False: pause_state() says no.
    bool pause_for(int minutes, int64_t now_epoch_s) noexcept;
    void resume(int64_t now_epoch_s = 0) noexcept;
    void extend_minutes(int minutes) noexcept;
    // Adjust Block: `secs` are left from now on, and the block runs. Time already spent still counts.
    void shorten_to(int secs, int64_t now_epoch_s) noexcept;
    // Where to pick the running block up again. A one-off block keeps it as its first step.
    void note_next_step(const std::string& step);
    bool complete_active(int64_t now_epoch_s = 0); // false: a Lockdown block is not completed early
    // complete_active(), then the After Block habits. Every completed block sets them off, however soon
    // after the last one; completing a habit does not.
    std::vector<ReminderEvent> complete_block(int64_t now_epoch_s);
    void stop_active(int64_t now_epoch_s = 0, bool log_partial = true);
    // Ends a block that was not meant to run: not completed, and a start still to come today reminds again.
    // Time from 3 minutes on is logged, as for any stopped block. False: session_can_cancel() says no.
    bool cancel_active(int64_t now_epoch_s);

    // Park & Close: today's unfinished one-off Work blocks move to the same time a day later. Repeating
    // ones keep their time and still remind today.
    int count_unfinished_work(int64_t now_epoch_s) const;
    int park_work(int64_t now_epoch_s); // returns how many

    // Testing Mode fast-forward helpers
    SchedulerTickResult fast_forward_seconds(int seconds, int64_t now_epoch_s);

    // Call once per second (with monotonic dt_sec = 1) and current wall-clock epoch.
    SchedulerTickResult tick(int dt_sec, int64_t now_epoch_s);

    // Startup & wake catch-up: finds un-fired reminders scheduled earlier today.
    // Recent misses (<= recent_window_sec, default 60m) fire immediately; older misses go to calm carryover.
    MissedRemindersResult collect_missed_reminders(int64_t now_epoch_s, int recent_window_sec = 3600);

    // Called when OS resumes from Sleep/Hibernation (PBT_APMRESUMEAUTOMATIC / Android wake).
    PowerResumeResult handle_power_resume(int64_t real_sleep_sec, int64_t now_epoch_s);

    // Event-Anchored Habit Triggers (PC unlock, Idle >15m return, After Block, Home Wi-Fi, Morning Unlock)
    std::vector<ReminderEvent> fire_anchor_event(TriggerType trigger, int64_t now_epoch_s, bool ignore_cooldown = false);

    // Computes the next upcoming clock-based reminder (for OS alarm scheduling like Android AlarmManager.setAlarmClock)
    std::optional<ReminderEvent> next_scheduled_reminder(int64_t now_epoch_s) const;

    // Lists all upcoming clock reminders within the next 7 days sorted chronologically
    std::vector<ReminderEvent> upcoming_clock_reminders(int64_t now_epoch_s) const;

    // Computes sightline visibility & structured content (visible only when a block is active or starts within lead_seconds)
    SightlineStatus compute_sightline_status(int64_t now_epoch_s, bool off_duty, int lead_seconds = 300) const;

    // Builds the 1-line Ambient Sightline cue
    std::string build_sightline_cue(int64_t now_epoch_s, bool off_duty) const;

    // Picks an optional Free-Time Suggestion from Shelves (prefer_fun=true for Off-Duty / end-of-day shutdown)
    std::optional<ShelfItem> pick_free_time_suggestion(bool prefer_fun, int max_minutes, int offset_index = 0) const;

    // Converts "HH:MM" local time today (or tomorrow / next matching weekday) into epoch seconds
    static int64_t next_epoch_for_hhmm(const std::string& hhmm, int64_t now_epoch_s);
    static int64_t next_epoch_for_task(const TaskBlock& task, int64_t now_epoch_s, int reset_hour_local = 4);
    static int64_t today_epoch_for_hhmm(const std::string& hhmm, int64_t now_epoch_s);
    static int local_wday(int64_t now_epoch_s);
    static bool parse_hhmm(const std::string& hhmm, int& out_hour, int& out_min);
    static std::string compute_end_hhmm(const std::string& start_hhmm, int duration_minutes);

    const ActiveSession& session() const noexcept { return session_; }
    ActiveSession& session() noexcept { return session_; }

    // Allow re-triggering a clock reminder in testing mode
    void clear_fired_today_cache() { fired_clock_keys_.clear(); store_.clear_fired_reminders(); }

    // The occurrence of `t` on the logical day of now: the next one later today, else the last one
    // earlier today (a legacy one-off block's only start), or none.
    std::optional<Occurrence> occurrence_for_day(const TaskBlock& t, int64_t now_epoch_s) const;

private:
    bool occurrence_consumed(const TaskBlock& t, const Occurrence& o) const;
    // Today's starts of a Work block that is not done today, passed or still to come.
    std::vector<Occurrence> unfinished_today(const TaskBlock& t, int64_t now_epoch_s) const;
    SessionLog log_active_session(int64_t ended_s, int64_t dur_s, bool completed);
    void end_session() noexcept;
    void end_pause(int64_t now_epoch_s) noexcept; // the next pause opens after as long again

    SqliteStore& store_;
    int reset_hour_ = 4;
    ActiveSession session_{};
    std::string saved_session_key_; // what save_session() last wrote, without its clock
    std::unordered_set<std::string> fired_clock_keys_;
};

} // namespace lucent
