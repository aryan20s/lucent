#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace lucent {

enum class Strictness : int {
    L1_Gentle = 1,
    L2_Focused = 2,
    L3_Lockdown = 3,
    Rest = 4
};

enum class LifeBucket : int {
    Work = 0,
    Hobby = 1,
    Fun = 2,
    Rest = 3
};

enum class TriggerType : int {
    Clock = 0,
    PcUnlock = 1,
    IdleReturn15m = 2,
    AfterBlock = 3,
    HomeWifi = 4,
    MorningUnlock = 5
};

enum class PadTimbre : int {
    Warm = 0,
    Glass = 1,
    Velvet = 2,
    Drift = 3
};

struct PadConfig {
    std::string seed = "PAD-4F9A";
    PadTimbre timbre = PadTimbre::Warm;
    float min_hz = 200.0f;
    float max_hz = 500.0f;
    float step_sec = 0.42f;
    int note_count = 4;
    float attack_sec = 0.22f;
    float release_sec = 1.9f;
    float warmth_hz = 600.0f; // User-chosen default warmth cutoff
};

struct MotifNote {
    float freq_hz = 330.0f;
    float norm = 0.5f; // 0..1 position inside [min_hz, max_hz]
};

// How a block repeats: an iCalendar RRULE subset (FREQ, INTERVAL, BYDAY, BYMONTHDAY, BYSETPOS,
// UNTIL, COUNT), anchored on the block's first day. Monthly rules take their day or weekday from it.
enum class RepeatFreq : int { None = 0, Daily = 1, Weekly = 2, Monthly = 3 };
enum class MonthlyBy : int { DayOfMonth = 0, NthWeekday = 1, LastWeekday = 2 };
enum class RepeatEnd : int { Never = 0, Until = 1, Count = 2 };

struct RepeatRule {
    RepeatFreq freq = RepeatFreq::None;
    int interval = 1;              // every N days / weeks / months
    uint8_t weekdays = 0;          // Weekly: bit 0 = Sun .. bit 6 = Sat
    MonthlyBy monthly = MonthlyBy::DayOfMonth;
    RepeatEnd end = RepeatEnd::Never;
    std::string until;             // YYYY-MM-DD, inclusive (RepeatEnd::Until)
    int count = 0;                 // number of days (RepeatEnd::Count)

    static RepeatRule daily(int every = 1) {
        RepeatRule r; r.freq = RepeatFreq::Daily; r.interval = every; return r;
    }
    static RepeatRule weekly(uint8_t days, int every = 1) {
        RepeatRule r; r.freq = RepeatFreq::Weekly; r.interval = every; r.weekdays = days; return r;
    }
    static RepeatRule monthly_by(MonthlyBy by, int every = 1) {
        RepeatRule r; r.freq = RepeatFreq::Monthly; r.interval = every; r.monthly = by; return r;
    }
    bool operator==(const RepeatRule& o) const noexcept {
        return freq == o.freq && interval == o.interval && weekdays == o.weekdays && monthly == o.monthly &&
               end == o.end && until == o.until && count == o.count;
    }
    bool operator!=(const RepeatRule& o) const noexcept { return !(*this == o); }
};

// One day of a repeating block changed on its own: skipped, or moved to another day, time or length.
struct TaskException {
    std::string series_day;   // YYYY-MM-DD: the day of the series it replaces
    bool skipped = false;
    std::string day;          // YYYY-MM-DD it runs on instead
    std::string start_time;   // HH:MM
    int duration_minutes = 0;
};

// A combination: matches only what all of its filled fields match. An exe and a package are the same app on
// two systems, so either one will do.
struct MatchAll {
    std::string exe;
    std::string title;
    std::string url;
    std::string package;

    bool operator==(const MatchAll&) const = default;
};

// What recognizes an app, page or window (rule_match.hpp). Time matches when any filled match field or
// combination does and no filled exclude field does, whatever its kind. Every match is case-sensitive; titles,
// URLs and packages are ECMAScript regexes searched anywhere in their text.
struct MatchRules {
    std::string exe;         // full Windows executable names, comma-separated ("WhatsApp.Root.exe")
    std::string title;       // the window title
    std::string url;         // the page URL (browser extension or Android)
    std::string package;     // the Android package name
    std::string not_exe;     // the same four kinds, excluded
    std::string not_title;
    std::string not_url;
    std::string not_package;
    std::vector<MatchAll> all{}; // each one matches on its own

    bool operator==(const MatchRules&) const = default;
};

struct TaskBlock {
    std::string id;
    std::string start_time = "16:30";
    std::string end_time = "17:30";
    int duration_minutes = 60;
    std::string title;
    std::string description;          // what the task involves, in the user's words; Tier 3 and Tier 4 read it
    std::string context_cluster = "general";
    Strictness strictness = Strictness::L2_Focused;
    PadConfig pad{};
    bool completed = false;
    bool active = false;
    bool active_tiny = false;         // Active session was started in 5-min mode (restored on restart)

    // Lucent v2 anti-forgetting / anti-inertia fields
    LifeBucket bucket = LifeBucket::Work;
    std::string tiny_action;
    std::string launch_target;
    bool opt_in_verify = false;
    bool local_presence_check = false;
    bool in_todays_three = false;
    int snooze_count = 0;
    std::string status = "scheduled"; // scheduled | active | completed
    int64_t scheduled_epoch_s = 0;    // Legacy one-off start instant, used only while start_date is empty
    std::string start_date;           // YYYY-MM-DD: a one-off block's date, or a repeating block's first day
    RepeatRule repeat{};              // RepeatFreq::None = once
    std::vector<TaskException> exceptions; // days of a repeating block changed on their own
    std::string last_completed_day;   // YYYY-MM-DD logical day bucket when repeating block was last completed
    MatchRules allowed;               // Per-block whitelist: what Focused and Lockdown always let through
    std::string due_day;              // YYYY-MM-DD it has to be finished by, or empty
    std::string steps;                // the steps after tiny_action, one a line (checklist.hpp)
};

inline bool task_is_repeating(const TaskBlock& t) noexcept {
    return t.repeat.freq != RepeatFreq::None;
}

inline bool task_completed_for_day(const TaskBlock& t, const std::string& day_bucket) noexcept {
    if (task_is_repeating(t)) {
        return !day_bucket.empty() && t.last_completed_day == day_bucket;
    }
    return t.completed;
}

// Weekday names of a weekly mask, Monday first ("Mon, Wed, Fri"), or its usual name.
inline std::string repeat_mask_label(uint8_t mask) {
    const uint8_t m = static_cast<uint8_t>(mask & 0x7Fu);
    if (m == 0) return "Once";
    if (m == 0x7Fu) return "Daily";
    if (m == 0x3Eu) return "Weekdays";
    if (m == 0x41u) return "Weekends";
    static constexpr int kOrder[7] = {1, 2, 3, 4, 5, 6, 0}; // Mon..Sun
    static constexpr const char* kNames[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    std::string out;
    for (int d : kOrder) {
        if ((m & static_cast<uint8_t>(1u << d)) != 0) {
            if (!out.empty()) out += ", ";
            out += kNames[d];
        }
    }
    return out;
}

struct HabitTrigger {
    std::string id;
    std::string task_id; // Optional linked task ID
    std::string title;
    std::string tiny_action;
    std::string launch_target;
    TriggerType trigger_type = TriggerType::Clock;
    std::string trigger_spec; // e.g. "18:00" or "First PC unlock"
    Strictness strictness = Strictness::L1_Gentle;
    LifeBucket bucket = LifeBucket::Work;
    int duration_minutes = 5;
    PadConfig pad{};
    bool enabled = true;
    int64_t last_fired_epoch_s = 0;
};

// One of the user's own lists in Personal Shelves. A new database has Pending, To-Watch, To-Play and
// Hobbies (ids 0 to 3), which can be renamed and deleted like any other.
struct Shelf {
    int id = -1; // below 0: not saved yet
    std::string name;
    LifeBucket bucket = LifeBucket::Fun; // what time spent on its items counts as
    int position = -1; // order of the lists; below 0 puts a new one last
};
// To-Watch: its items count episodes unless told otherwise.
inline constexpr int kWatchShelf = 1;

struct ShelfItem {
    std::string id;
    int shelf = 0;                         // Shelf::id
    LifeBucket bucket = LifeBucket::Work;  // its shelf's, filled in when read
    std::string title;
    int est_minutes = 25;
    std::string energy_level = "Med"; // Low | Med | High
    std::string progress_cursor;      // e.g. "Ep 12", "Pt.4", "40%"
    std::string launch_target;
    std::string tiny_action;
    bool completed = false;
    std::string due_day;              // YYYY-MM-DD, or empty
    std::string steps;                // the steps after tiny_action, one a line
};

struct UsageSpan {
    std::string span_id;
    std::string service_id;
    std::string device_id;
    std::string day_bucket; // YYYY-MM-DD anchored to 04:00 AM
    int64_t start_epoch_s = 0;
    int64_t end_epoch_s = 0;
    bool contextual_exempt = false;
    // Why this time counted: the rule kind ("exe" | "package" | "url" | "title"), the text it
    // matched, and the app it happened in. Empty on spans recorded before rules were separate.
    std::string match_kind;
    std::string match_text;
    std::string match_app;
};

struct ReminderEvent {
    std::string id;
    std::string source_id;
    bool is_habit = false;
    std::string title;
    std::string tiny_action;
    std::string launch_target;
    Strictness strictness = Strictness::L1_Gentle;
    LifeBucket bucket = LifeBucket::Work;
    int duration_minutes = 25;
    PadConfig pad{};
    std::string trigger_reason; // e.g. "Scheduled 18:00", "Returned from 15m idle"
    int64_t fire_epoch_s = 0;
};

// Days taken off, a balance: 3 to begin with, and one more for every 2 days with a Work session.
struct DaysOff {
    static constexpr int kStart = 3;
    static constexpr int kWorkDaysEach = 2;
    int left = kStart;
    int work_days_to_next = kWorkDaysEach;
    bool today = false;        // today is one of them
    bool worked_today = false; // a Work block was logged today
    int64_t work_sec_today = 0; // in logged Work blocks
};

struct AppSettings {
    bool testing_mode = false;
    bool sightline_enabled = true;
    bool fullscreen_breakthrough = true;
    bool close_to_tray = true;
    bool off_duty = false;
    std::string off_duty_day; // logical day bucket Off-Duty began on: it ends with that day
    bool cloudflare_sync_enabled = false;
    bool opt_in_verify_default = false;
    bool local_presence_default = false;
    bool activity_tracking_enabled = true;
    bool input_stats_enabled = true;  // keyboard and mouse statistics (Windows)
    bool guard_enforcement_enabled = true;
    int afk_threshold_sec = 180;
    int daily_reset_hour = 4;
    bool morning_plan = true;         // cover the screen with Plan Today when the day is first used
    std::string plan_day;             // logical day bucket last planned (or taken off)
    bool time_checks = true;          // ask what is next after a while without a block
    int task_from_min = 9 * 60;       // hours Plan Today picks times in; an end before the start is the next day
    int task_to_min = 22 * 60;
    bool reopen_when_closed = true;   // quitting only lasts a while, and a killed app comes back (Windows)
    std::string quit_day;             // logical day bucket quit_hours counts
    int quit_hours = 0;               // times it was quit for an hour that day
    int64_t day_off_at = 0;           // when the latest day off was taken
    // Turning these off waits while there are limits (categories::looser_from). 0: nothing waits
    int64_t tracking_off_at = 0;
    int64_t guard_off_at = 0;
    int64_t reopen_off_at = 0;
    int deep_work_cap_minutes = 240;
    // Non-punitive rolling consistency goals (replaces fragile consecutive streaks)
    int consistency_window_days = 20; // 14 | 20 | 30 rolling days
    int consistency_target_pct = 75;  // 0 (Off) | 60 | 75 | 85
    int daily_baseline_minutes = 15;  // 5 | 15 | 30 | 45 min Work/Hobby/Focus baseline
    float mouse_cpi = 800.0f; // Physical mouse sensor DPI/CPI for accurate meter tracking
    int win_x = -1;
    int win_y = -1;
    int win_w = 1040;
    int win_h = 700;
    bool win_maximized = false;
    PadConfig default_pad{};
};

// Activity tracking data types
struct ActivityEvent {
    int64_t id = 0; // 0 => insert new row; >0 => update existing coalesced row in-place
    std::string day_bucket;
    int64_t start_epoch_s = 0;
    int64_t end_epoch_s = 0;
    std::string app_exe;
    std::string window_title;
    std::string domain;
    std::string url;
    std::string category = "Uncategorized";
    LifeBucket bucket = LifeBucket::Work;
    bool is_afk = false;
};

struct CategoryRule {
    std::string id;
    MatchRules rules;
    std::string category = "Work";
    LifeBucket bucket = LifeBucket::Work;
    static constexpr int kNewest = -2147483647 - 1;
    int priority = kNewest; // lower wins. kNewest: a new rule goes before every other, a stored one keeps its place
    std::string name;       // never empty once stored (see categories::default_name)
    int daily_limit_sec = -1;   // time a day before it is blocked; 0 blocks always, below 0 is no limit
    int checkin_every_sec = 0;  // with a limit: pause for a check-in every N seconds of use; 0 = off
    bool allow_off_duty = false; // with a limit: none from Park & Close (or a day off) until the daily reset
    int64_t limit_since_s = 0;   // when it got its limit, for undoing a new one; 0 for one from before

    bool has_limit() const noexcept { return daily_limit_sec >= 0; }
};

struct ActivityItemTotal {
    std::string label;    // app_exe or domain
    std::string category;
    LifeBucket bucket = LifeBucket::Work;
    int64_t seconds = 0;
    bool has_pages = false; // an app that showed websites: a browser
};

struct ActivityCategoryTotal {
    std::string category;
    LifeBucket bucket = LifeBucket::Work;
    int64_t seconds = 0;
};

struct ActivitySummary {
    int64_t active_seconds = 0;
    int64_t afk_seconds = 0;
    int64_t work_seconds = 0;
    int64_t hobby_seconds = 0;
    int64_t fun_seconds = 0;
    int64_t drift_seconds = 0;
    std::vector<ActivityCategoryTotal> categories;
    std::vector<ActivityItemTotal> top_apps;
    std::vector<ActivityItemTotal> top_domains;
    std::vector<ActivityEvent> timeline;
};

// Productivity & Progress Statistics (zero fake data — computed strictly from real sessions, activity & milestones)
struct SessionLog {
    int64_t id = 0;
    std::string day_bucket;
    int64_t started_epoch_s = 0;
    int64_t ended_epoch_s = 0;
    int64_t duration_sec = 0;
    std::string title;
    LifeBucket bucket = LifeBucket::Work;
    Strictness strictness = Strictness::L1_Gentle;
    bool tiny_mode = false;
    bool completed = true;
    std::string source_kind = "block"; // block | habit | shelf | ad_hoc
    bool extended_from_tiny = false;   // Started via 5-min floor and continued/extended
    std::string task_id;               // empty for one without a block, and for those logged before 2026-12-31
};
// A session that was not completed counts from this length on.
inline constexpr int kPartialSessionSec = 180;

struct MilestoneEvent {
    int64_t id = 0;
    std::string day_bucket;
    int64_t epoch_s = 0;
    std::string kind;   // habit_done | shelf_progress | off_duty
    std::string title;
    std::string detail; // Anchor label ("After Block") or shelf progress cursor ("Ep 13")
};

// Something the guard blocked: what it was, and the reason shown for it.
struct BlockRecord {
    int64_t id = 0;
    std::string day_bucket;
    int64_t epoch_s = 0;
    std::string app;     // exe or package; "browser" when the extension blocked a tab
    std::string target;  // the name on the card: a limit, a site or an app
    std::string title;   // the page or window
    std::string source;  // GuardDecision::source
    std::string reason;
    std::string context; // the focus block it happened in, if any
};

struct DailyProgressPoint {
    std::string day_bucket;
    std::string short_label; // e.g. "12-16" or "Today"
    int64_t focus_seconds = 0;
    int64_t work_seconds = 0;
    int64_t hobby_seconds = 0;
    int64_t fun_seconds = 0;
    int64_t drift_seconds = 0;
    int completed_blocks = 0;
    int partial_sessions = 0;
    int tiny_starts = 0;
    int habits_done = 0;
    int shelf_advances = 0;
    bool qualified = false;   // Met daily baseline (block, habit, or >= baseline Work+Hobby/Focus)
    bool light_day = false;   // Partial effort / 5-min start / shelf progress below full baseline
    bool within_quota = true; // Stayed within configured daily service limits
};

struct ProgressOptions {
    int range_days = 7; // 1 = Today, 7 = 7 Days, 30 = 30 Days, <= 0 = All time
    int consistency_window_days = 20;
    int consistency_target_pct = 75;
    int daily_baseline_minutes = 15;
};

struct ProgressSummary {
    // Selected range totals (Today / 7 Days / 30 Days)
    int64_t focus_seconds = 0;
    int completed_blocks = 0;
    int partial_sessions = 0;
    int tiny_starts = 0;
    int tiny_breakthroughs = 0; // 5-min starts that completed or extended into flow
    int64_t tiny_breakthrough_seconds = 0;

    // Resilient Rolling Consistency (never resets to 0 on a missed day)
    int consistency_window_days = 20;
    int consistency_target_pct = 75;
    int consistency_target_days = 15;
    int qualified_days = 0;
    int light_days = 0;
    int consistency_pct = 0; // 0..100
    bool goal_met = false;

    // Chosen Life Balance vs. Mindless Drift (selected range)
    int intentional_pct = -1; // 0..100, or -1 if no active time recorded yet
    int64_t work_seconds = 0;
    int64_t hobby_seconds = 0;
    int64_t fun_seconds = 0;
    int64_t drift_seconds = 0;
    int64_t prior_drift_seconds = -1; // -1 when prior equal window has no recorded activity

    // Guard Quota Adherence (selected range, when service limits exist)
    int quota_tracked_days = 0;
    int quota_within_days = 0;

    // Habits, Personal Shelves & Guilt-Free Off-Duty (selected range)
    int habits_done = 0;
    std::string top_habit_anchor;
    int shelf_advances = 0;
    int off_duty_evenings = 0;

    // Chronotype / Best Focus Window (computed from recent 30d sessions + Work/Hobby activity)
    std::string best_focus_window;
    int best_focus_window_pct = 0;
    std::array<int64_t, 4> focus_by_period{}; // [Morning, Afternoon, Evening, Late]

    // Visual series (chronological oldest -> today)
    std::vector<DailyProgressPoint> rolling_days;
    std::vector<DailyProgressPoint> daily; // 7 days for Today and 7 Days, else 30
    std::vector<SessionLog> recent_wins;
};

enum class GuardVerdict : int {
    Allow = 0,
    Block = 1,
    Uncertain = 2
};

struct GuardEntry {
    std::string context_cluster;
    std::string target; // URL / domain + title
    GuardVerdict verdict = GuardVerdict::Allow;
    float confidence = 0.95f;
    std::string source = "cache"; // tier0-rule | cache | decision-2 | helium | offline
    std::string category = "study_research";
    bool pinned = false;
    std::string once;           // a pin for a while: GuardEngine::once_scope() it was made in. Empty: for good
};

struct VerificationResult {
    bool passed = false;
    bool always = false;        // an appeal passed for good, not once
    float dod_probability = 0.44f;
    int effort_score = 3;
    std::string model = "gemini-decision-2";
    std::string reasoning;
    bool appealed = false;
    int points_awarded = 0;
    int unlock_minutes_awarded = 0;
};

struct EmergencyExitRecord {
    std::string timestamp;
    std::string task_title;
    std::string justification;
    bool escalated = false;
    int64_t id = 0;
    std::string reflection;
};

struct RewardItem {
    std::string id;
    std::string name;
    int cost_points = 100;
};

struct TelemetrySnapshot {
    double mouse_meters_week = 0.0;
    double mouse_meters_year = 0.0;
    uint64_t keystrokes_month = 0;
    uint64_t clicks_week = 0;
    double verified_pass_rate = 0.0;
    int focus_score = 0;
    int pct_deep = 0;
    int pct_study = 0;
    int pct_admin = 0;
    int pct_idle = 0;
    int pct_blocked = 0;

    // Aggregate virtual-key counts for 30 visual keys (zero raw text logging!)
    std::array<uint32_t, 30> key_heat{};
    // Normalized 16x9 screen mouse dwell grid
    static constexpr int kMouseGridW = 16;
    static constexpr int kMouseGridH = 9;
    std::array<float, kMouseGridW * kMouseGridH> mouse_grid{};
};

inline const char* strictness_label(Strictness s) noexcept {
    switch (s) {
    case Strictness::L1_Gentle:   return "Gentle";
    case Strictness::L2_Focused:  return "Focused";
    case Strictness::L3_Lockdown: return "Lockdown";
    case Strictness::Rest:        return "Rest";
    }
    return "Focused";
}

inline const char* bucket_label(LifeBucket b) noexcept {
    switch (b) {
    case LifeBucket::Work:  return "Work";
    case LifeBucket::Hobby: return "Hobby";
    case LifeBucket::Fun:   return "Fun";
    case LifeBucket::Rest:  return "Rest";
    }
    return "Work";
}

inline const char* trigger_type_label(TriggerType t) noexcept {
    switch (t) {
    case TriggerType::Clock:         return "Clock";
    case TriggerType::PcUnlock:      return "System Unlock";
    case TriggerType::IdleReturn15m: return "Idle 15 min";
    case TriggerType::AfterBlock:    return "After Block";
    case TriggerType::HomeWifi:      return "Home Wi-Fi";
    case TriggerType::MorningUnlock: return "Morning Unlock";
    }
    return "Clock";
}

inline const char* timbre_label(PadTimbre t) noexcept {
    switch (t) {
    case PadTimbre::Warm:   return "Warm";
    case PadTimbre::Glass:  return "Glass";
    case PadTimbre::Velvet: return "Velvet";
    case PadTimbre::Drift:  return "Drift";
    }
    return "Warm";
}

} // namespace lucent
