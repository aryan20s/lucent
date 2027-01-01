#pragma once

#include "lucent/activity_files.hpp"
#include "lucent/categories.hpp"
#include "lucent/types.hpp"

#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

struct sqlite3;

namespace lucent {

// Embedded SQLite3 (WAL mode) persistence layer shared across Windows & Android. The database holds what the
// user makes and small records; activity and limit usage are in files of their own beside it (ActivityFiles).
struct GuardTarget;

class SqliteStore {
public:
    SqliteStore() = default;
    ~SqliteStore();

    SqliteStore(const SqliteStore&) = delete;
    SqliteStore& operator=(const SqliteStore&) = delete;

    // Opens (or creates) the SQLite database at `db_path` (":memory:" supported for tests).
    // Enables WAL mode, initializes v2 schema, and seeds starter rows if brand-new.
    // False, and closed, when it cannot be written: last_error() says why.
    bool open(const std::string& db_path, bool seed_if_empty = true);
    void close();
    bool is_open() const noexcept;
    std::string last_error() const;
    // Names this device's activity files: "desktop-3fa9c1…", made once per database.
    std::string device_id() const;

    // Tasks CRUD
    std::vector<TaskBlock> list_tasks() const;
    std::optional<TaskBlock> get_task(const std::string& id) const;
    bool upsert_task(const TaskBlock& task);
    bool delete_task(const std::string& id);
    bool set_task_completed(const std::string& id, bool completed);
    bool mark_task_completed_for_day(const std::string& id, const std::string& day_bucket);
    // Takes that back: the block is to do again, and its completed sessions of that day count as stopped ones do.
    // `changed` gets those sessions as they were, for add_session_log().
    bool unmark_task_completed_for_day(const std::string& id, const std::string& day_bucket, std::vector<SessionLog>* changed = nullptr);
    // Completed (task id, day bucket) pairs in [from_bucket, to_bucket], as "id|YYYY-MM-DD".
    std::unordered_set<std::string> list_task_completions(const std::string& from_bucket,
                                                          const std::string& to_bucket) const;
    // Adds an exe or Android package to a block's whitelist by its exact name (rule_match::add_app).
    // Adds an app or page to the block's whitelist (rule_match::allow_target). False: it could not be added.
    bool allow_for_task(const std::string& id, const GuardTarget& target);
    bool set_task_status(const std::string& id, const std::string& status);
    // Counts a delayed reminder. The count is of `day_bucket` only, and starting the block clears it.
    bool increment_task_snooze(const std::string& id, const std::string& day_bucket);
    // Marks `id` as the one active task (or none when empty), recording whether it runs in 5-min mode.
    bool set_active_task(const std::string& id, bool tiny_mode = false);
    // The running session as SchedulerEngine wrote it, so a restart continues it (empty: none).
    bool save_session_state(const std::string& state);
    std::string load_session_state() const;
    // Anything else that must survive a restart, by name (empty: none).
    bool save_app_state(const std::string& key, const std::string& value);
    std::string load_app_state(const std::string& key) const;

    // Apps the guard has muted, so a copy that was killed meanwhile does not leave them silent
    bool save_muted_apps(const std::vector<std::string>& exes);
    std::vector<std::string> list_muted_apps() const;

    // Event-Anchored Habits CRUD
    std::vector<HabitTrigger> list_habits() const;
    bool upsert_habit(const HabitTrigger& habit);
    bool delete_habit(const std::string& id);
    bool mark_habit_fired(const std::string& id, int64_t epoch_s);
    // Habits asked to come back later (one time each); taking those due by `until_epoch_s` removes them.
    bool delay_habit(const std::string& id, int64_t at_epoch_s);
    std::vector<std::pair<std::string, int64_t>> take_delayed_habits(int64_t until_epoch_s);

    // Personal Shelves: the user's lists, in order, and the items on them
    std::vector<Shelf> list_shelves() const;
    // Adds or changes a list; returns its id, or -1 on failure.
    int upsert_shelf(const Shelf& shelf);
    bool delete_shelf(int id); // and its items
    // What is wrong with a list's name, or empty: every list needs one of its own.
    static std::string shelf_name_problem(const std::vector<Shelf>& shelves, int id, const std::string& name);
    std::vector<ShelfItem> list_shelf_items() const;
    bool upsert_shelf_item(const ShelfItem& item);
    bool delete_shelf_item(const std::string& id);
    // Advances episode/part progress (e.g. "Ep 12" -> "Ep 13") and returns updated cursor.
    std::string advance_shelf_progress(const std::string& id);

    // Time spent toward the daily limits of category rules (service_id is the rule's id): CRDT interval-union spans
    bool add_usage_span(const UsageSpan& span);
    std::vector<UsageSpan> list_usage_spans(const std::vector<std::string>& day_buckets) const;
    // Use per limit and day, each as one span of that length: what Progress judges limits by.
    std::vector<UsageSpan> list_limit_totals(const std::vector<std::string>& day_buckets) const;
    // Computes exact interval-union used seconds for a service on a given 4AM day bucket
    // (excludes contextual_exempt spans, which Windows no longer records, never double-counts overlapping PC + phone spans).
    int64_t compute_used_seconds(const std::string& service_id, const std::string& day_bucket) const;

    // Decision Cache persistence
    std::vector<GuardEntry> list_decision_cache(size_t limit = 64) const;
    bool upsert_decision_cache(const GuardEntry& entry);
    bool delete_decision_cache_entry(const std::string& context_cluster, const std::string& target);
    bool delete_decisions_for(const std::string& context_cluster); // approved appeals stay
    bool clear_decision_cache();

    // Activity tracking (coalesced activity events + category rules)
    bool upsert_activity_event(ActivityEvent& ev);
    int insert_activity_events_bulk(const std::vector<ActivityEvent>& events);
    std::vector<ActivityEvent> list_activity_events(const std::vector<std::string>& day_buckets,
                                                    const std::string& filter_query = "") const;
    // The same time added up: per window, and per hour and category. Each total is one event of that length.
    std::vector<ActivityEvent> list_window_totals(const std::vector<std::string>& day_buckets) const;
    std::vector<ActivityEvent> list_hour_totals(const std::vector<std::string>& day_buckets) const;
    ActivitySummary activity_summary(const std::vector<std::string>& day_buckets, const std::string& filter_query = "",
                                     size_t max_items = 12) const;
    // Category rules with their optional daily limits, in matching order: the newest first.
    std::vector<CategoryRule> list_category_rules() const;
    bool upsert_category_rule(const CategoryRule& rule);
    // Adds the built-in category rules once per database; true when it did, so history can be sorted again.
    bool add_default_category_rules();
    bool delete_category_rule(const std::string& id);
    // Changes of limited rules that wait (categories::split_edit), one per rule at most.
    bool set_rule_change(const categories::RuleChange& change);
    bool clear_rule_change(const std::string& rule_id);
    std::vector<categories::RuleChange> list_rule_changes() const;
    int apply_rule_changes(int64_t now_s); // those that are due; returns how many
    bool save_count_idle(const categories::CountIdle& list);
    categories::CountIdle load_count_idle() const;
    // Puts all recorded activity in the categories these rules give it; returns how many events changed.
    int reclassify_activity_events(const std::vector<CategoryRule>& user_rules);

    // Real Completed & Partial Focus Sessions (for Productivity & Progress statistics)
    // Returns its id, or 0 when it was not saved. One that has an id takes the place of the one saved under it.
    int64_t add_session_log(const SessionLog& log);
    bool delete_session_log(int64_t id);
    // Counting starts on the first day this is asked. A day off is no working day, whatever is done on it. A working
    // day needs a completed Work block; one stopped early counted too until the 'work_done_since' of app_state.
    DaysOff days_off(const std::string& today_bucket);
    bool set_day_off(const std::string& day_bucket, bool off);
    bool is_day_off(const std::string& day_bucket) const;
    std::vector<SessionLog> list_session_logs(const std::vector<std::string>& day_buckets) const;
    std::vector<SessionLog> list_recent_session_logs(size_t limit = 16) const;

    // Habit follow-through, Shelf progress, and Off-Duty milestones
    bool add_milestone_event(const MilestoneEvent& ev);
    std::vector<MilestoneEvent> list_milestone_events(const std::vector<std::string>& day_buckets) const;

    // What the guard blocked and why, newest first
    bool add_block_record(const BlockRecord& rec);
    std::vector<BlockRecord> list_block_records(const std::vector<std::string>& day_buckets, size_t limit = 200) const;

    // Real Persistent Telemetry (zero fake numbers!)
    struct PersistedTelemetry {
        static constexpr int kHeatW = 64;
        static constexpr int kHeatH = 36;
        static constexpr int kHeatCells = kHeatW * kHeatH;
        static constexpr int kKeys = 103; // a full-size keyboard; counts saved with fewer keys load as the first ones

        double mouse_meters_today = 0.0;
        double mouse_meters_total = 0.0;
        uint64_t keystrokes_today = 0;
        uint64_t keystrokes_total = 0;
        uint64_t clicks_today = 0;
        uint64_t clicks_total = 0;
        int shipped_blocks_total = 0;
        int focus_seconds_today = 0;
        std::string day_bucket;
        std::array<uint32_t, kKeys> key_heat{};
        std::array<float, kHeatCells> move_grid{};
        std::array<float, kHeatCells> click_grid{};
    };
    PersistedTelemetry load_telemetry(const std::string& today_bucket) const;
    bool save_telemetry(const PersistedTelemetry& t);

    // Batched periodic flush: writes any dirty telemetry, open activity event, and open usage span.
    bool flush_periodic_batch(const PersistedTelemetry* telemetry_opt,
                              ActivityEvent* activity_opt,
                              const UsageSpan* span_opt);

    // Real Emergency Exit History (zero fake entries!)
    std::vector<EmergencyExitRecord> list_emergency_exits(size_t limit = 20) const;
    bool add_emergency_exit(const EmergencyExitRecord& rec);
    int64_t add_emergency_exit_returning_id(const EmergencyExitRecord& rec);
    bool update_emergency_exit_reflection(int64_t id, const std::string& reflection);

    // Persistent reminder delivery log (prevents double-firing across restarts & hibernation)
    bool has_reminder_fired(const std::string& key) const;
    bool mark_reminder_fired(const std::string& key, int64_t fired_epoch_s);
    bool unmark_reminder_fired(const std::string& key);
    bool clear_fired_reminders();

    // Danger / QA helper: wipe user tables cleanly
    bool clear_all_user_data();

    // Settings
    AppSettings load_settings() const;
    bool save_settings(const AppSettings& s);

    // Helper: compute YYYY-MM-DD day bucket anchored to reset_hour_local (default 04:00 AM).
    static std::string compute_day_bucket(int64_t epoch_s, int reset_hour_local = 4);
    static std::vector<std::string> compute_recent_day_buckets(int64_t epoch_s, int days, int reset_hour_local = 4);
    static std::string generate_id(const char* prefix);

private:
    bool exec_sql_locked(const char* sql);
    bool init_schema_locked();
    void seed_defaults_locked();
    void migrate_task_schedules_locked(int64_t now_epoch_s);
    // Services, block whitelists and category rules saved as free text get separate match rules
    // (rule_match.hpp), and their old columns are dropped.
    void migrate_match_rules_locked();
    void merge_limits_into_rules_locked();
    std::vector<CategoryRule> list_category_rules_locked() const;
    bool upsert_category_rule_locked(const CategoryRule& rule);
    std::vector<std::string> column_names_locked(const char* table) const;
    bool save_telemetry_locked(const PersistedTelemetry& t);
    std::string load_device_id_locked();
    // Activity and limit usage were tables here: they move to files of their own, with time that was
    // counted twice taken out. The tables go once every month is stored.
    bool move_activity_to_files_locked();

    mutable std::mutex mu_;
    sqlite3* db_ = nullptr;
    std::string device_id_;
    mutable ActivityFiles files_; // reading opens and closes month files
    std::string last_error_;
};

} // namespace lucent
