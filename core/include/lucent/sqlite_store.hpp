#pragma once

#include "lucent/types.hpp"

#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

struct sqlite3;

namespace lucent {

// Embedded SQLite3 (WAL mode) persistence layer shared across Windows & Android.
class SqliteStore {
public:
    SqliteStore() = default;
    ~SqliteStore();

    SqliteStore(const SqliteStore&) = delete;
    SqliteStore& operator=(const SqliteStore&) = delete;

    // Opens (or creates) the SQLite database at `db_path` (":memory:" supported for tests).
    // Enables WAL mode, initializes v2 schema, and seeds starter rows if brand-new.
    bool open(const std::string& db_path, bool seed_if_empty = true);
    void close();
    bool is_open() const noexcept;
    std::string last_error() const;

    // Tasks CRUD
    std::vector<TaskBlock> list_tasks() const;
    std::optional<TaskBlock> get_task(const std::string& id) const;
    bool upsert_task(const TaskBlock& task);
    bool delete_task(const std::string& id);
    bool set_task_completed(const std::string& id, bool completed);
    bool mark_task_completed_for_day(const std::string& id, const std::string& day_bucket);
    // Completed (task id, day bucket) pairs in [from_bucket, to_bucket], as "id|YYYY-MM-DD".
    std::unordered_set<std::string> list_task_completions(const std::string& from_bucket,
                                                          const std::string& to_bucket) const;
    // Adds an exe or Android package to a block's whitelist by its exact name (rule_match::add_app).
    bool add_task_allowed_app(const std::string& id, const std::string& app);
    bool set_task_status(const std::string& id, const std::string& status);
    bool increment_task_snooze(const std::string& id);
    // Marks `id` as the one active task (or none when empty), recording whether it runs in 5-min mode.
    bool set_active_task(const std::string& id, bool tiny_mode = false);

    // Event-Anchored Habits CRUD
    std::vector<HabitTrigger> list_habits() const;
    bool upsert_habit(const HabitTrigger& habit);
    bool delete_habit(const std::string& id);
    bool mark_habit_fired(const std::string& id, int64_t epoch_s);

    // Personal Shelves (Pending, To-Watch, To-Play, Hobbies) CRUD
    std::vector<ShelfItem> list_shelf_items(std::optional<ShelfKind> kind_filter = std::nullopt) const;
    bool upsert_shelf_item(const ShelfItem& item);
    bool delete_shelf_item(const std::string& id);
    // Advances episode/part progress (e.g. "Ep 12" -> "Ep 13") and returns updated cursor.
    std::string advance_shelf_progress(const std::string& id);

    // Unified Cross-Device Service Quotas + CRDT Interval-Union Usage Spans
    std::vector<ServiceGroup> list_service_groups() const;
    bool upsert_service_group(const ServiceGroup& grp);
    bool delete_service_group(const std::string& id);
    bool add_usage_span(const UsageSpan& span);
    std::vector<UsageSpan> list_usage_spans(const std::vector<std::string>& day_buckets) const;
    bool clear_usage_spans_for_day(const std::string& day_bucket);
    // Computes exact interval-union used seconds for a service on a given 4AM day bucket
    // (excludes contextual_exempt spans, never double-counts overlapping PC + phone spans).
    int64_t compute_used_seconds(const std::string& service_id, const std::string& day_bucket) const;

    // Decision Cache persistence
    std::vector<GuardEntry> list_decision_cache(size_t limit = 64) const;
    bool upsert_decision_cache(const GuardEntry& entry);
    bool delete_decision_cache_entry(const std::string& context_cluster, const std::string& target);
    bool clear_decision_cache();

    // Phase 4: Native ActivityWatch Replacement (coalesced activity events + category rules)
    bool upsert_activity_event(ActivityEvent& ev);
    int insert_activity_events_bulk(const std::vector<ActivityEvent>& events);
    std::vector<ActivityEvent> list_activity_events(const std::vector<std::string>& day_buckets,
                                                    const std::string& filter_query = "") const;
    std::vector<CategoryRule> list_category_rules() const;
    bool upsert_category_rule(const CategoryRule& rule);
    bool delete_category_rule(const std::string& id);
    // Re-runs ActivityTracker::classify on all stored non-AFK activity_events in one WAL transaction.
    int reclassify_activity_events(const std::vector<CategoryRule>& user_rules);

    // Real Completed & Partial Focus Sessions (for Productivity & Progress statistics)
    bool add_session_log(const SessionLog& log);
    std::vector<SessionLog> list_session_logs(const std::vector<std::string>& day_buckets) const;
    std::vector<SessionLog> list_recent_session_logs(size_t limit = 16) const;

    // Habit follow-through, Shelf progress, and Off-Duty milestones
    bool add_milestone_event(const MilestoneEvent& ev);
    std::vector<MilestoneEvent> list_milestone_events(const std::vector<std::string>& day_buckets) const;

    // Real Persistent Telemetry (zero fake numbers!)
    struct PersistedTelemetry {
        static constexpr int kHeatW = 64;
        static constexpr int kHeatH = 36;
        static constexpr int kHeatCells = kHeatW * kHeatH;

        double mouse_meters_today = 0.0;
        double mouse_meters_total = 0.0;
        uint64_t keystrokes_today = 0;
        uint64_t keystrokes_total = 0;
        uint64_t clicks_today = 0;
        uint64_t clicks_total = 0;
        int shipped_blocks_total = 0;
        int focus_seconds_today = 0;
        std::string day_bucket;
        std::array<uint32_t, 30> key_heat{};
        std::array<float, kHeatCells> move_grid{};
        std::array<float, kHeatCells> click_grid{};
    };
    PersistedTelemetry load_telemetry(const std::string& today_bucket) const;
    bool save_telemetry(const PersistedTelemetry& t);

    // Batched periodic flush: writes any dirty telemetry, open activity event, and open usage span
    // inside a SINGLE SQLite WAL transaction to minimize disk I/O.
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
    std::vector<std::string> column_names_locked(const char* table) const;
    bool save_telemetry_locked(const PersistedTelemetry& t);
    bool upsert_activity_event_locked(ActivityEvent& ev);
    bool add_usage_span_locked(const UsageSpan& span);

    mutable std::mutex mu_;
    sqlite3* db_ = nullptr;
    std::string last_error_;
};

} // namespace lucent
