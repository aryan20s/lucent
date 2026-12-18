#pragma once

#include "lucent/sqlite_store.hpp"
#include "lucent/types.hpp"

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
    std::string definition_of_done;
    std::string tiny_action;
    std::string launch_target;
    std::string allowed_apps;          // Per-block whitelist synced from TaskBlock::allowed_apps
    LifeBucket bucket = LifeBucket::Work;
    Strictness strictness = Strictness::L1_Gentle;
    PadConfig pad{};
    int total_seconds = 0;
    int remaining_seconds = 0;
    int elapsed_seconds = 0;
    int64_t started_epoch_s = 0;
};

struct SchedulerTickResult {
    bool soft_block_ended = false;
    std::vector<ReminderEvent> fired_reminders;
};

struct MissedRemindersResult {
    std::vector<ReminderEvent> fire_now;             // Missed within recent_window_sec (e.g. 60m) -> show overlay now
    std::vector<std::string> stale_carryover_titles; // Missed >60m ago or yesterday -> calm carryover, no popup spam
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

    // Synchronize active session if a task is marked active in SQLite on startup.
    void sync_from_store(int64_t now_epoch_s);

    // Active block controls. Starting a block uses up its start for the day (a one-off block's
    // only start), early or late: that start passes without a reminder, and is not reported as
    // missed, even if the block is stopped first. A repeating block's later days stay pending.
    // Starting the block that is already the current session keeps its timer (returns true).
    bool start_task(const std::string& task_id, bool tiny_5min, int64_t now_epoch_s);
    // True while `task_id` is the block of the current session (running, paused or at 00:00).
    bool is_session_task(const std::string& task_id) const noexcept;
    void start_ad_hoc(const std::string& title, const std::string& tiny_action,
                      const std::string& launch_target, LifeBucket bucket,
                      Strictness strictness, int duration_minutes,
                      const PadConfig& pad, bool tiny_5min, int64_t now_epoch_s,
                      const std::string& source_kind = "ad_hoc",
                      const std::string& habit_anchor = "");
    void pause() noexcept;
    void resume() noexcept;
    void extend_minutes(int minutes) noexcept;
    void complete_active(int64_t now_epoch_s = 0);
    void stop_active(int64_t now_epoch_s = 0, bool log_partial = true);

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

private:
    // The start of `t` on the logical day of now (later today, else earlier today; a one-off
    // block's scheduled start), or 0 if it has none that day.
    int64_t occurrence_for_day(const TaskBlock& t, int64_t now_epoch_s) const;
    void consume_occurrence(const TaskBlock& t, int64_t now_epoch_s);
    bool occurrence_consumed(const TaskBlock& t, int64_t at_epoch_s) const;
    SessionLog log_active_session(int64_t ended_s, int64_t dur_s, bool completed);
    void end_session() noexcept;

    SqliteStore& store_;
    int reset_hour_ = 4;
    ActiveSession session_{};
    std::unordered_set<std::string> fired_clock_keys_;
};

} // namespace lucent
