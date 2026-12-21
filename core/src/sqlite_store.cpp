#include "lucent/sqlite_store.hpp"
#include "lucent/activity.hpp"
#include "lucent/pad_synth.hpp"
#include "lucent/recurrence.hpp"
#include "lucent/rule_match.hpp"

#include "sqlite3.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <random>
#include <sstream>
#include <unordered_map>

namespace lucent {

namespace {

std::string col_text(sqlite3_stmt* st, int col) {
    const unsigned char* txt = sqlite3_column_text(st, col);
    return txt ? std::string(reinterpret_cast<const char*>(txt)) : std::string();
}

void bind_text(sqlite3_stmt* st, int idx, const std::string& s) {
    sqlite3_bind_text(st, idx, s.c_str(), static_cast<int>(s.size()), SQLITE_TRANSIENT);
}

std::tm local_tm(int64_t epoch_s) {
    std::time_t tt = static_cast<std::time_t>(epoch_s);
    std::tm out{};
#ifdef _WIN32
    localtime_s(&out, &tt);
#else
    localtime_r(&tt, &out);
#endif
    return out;
}

PadConfig pad_from_cols(sqlite3_stmt* st, int base_col) {
    PadConfig p{};
    p.seed = col_text(st, base_col + 0);
    if (p.seed.empty()) p.seed = "PAD-4F9A";
    p.timbre = static_cast<PadTimbre>(sqlite3_column_int(st, base_col + 1) % 4);
    p.min_hz = static_cast<float>(sqlite3_column_double(st, base_col + 2));
    p.max_hz = static_cast<float>(sqlite3_column_double(st, base_col + 3));
    p.step_sec = static_cast<float>(sqlite3_column_double(st, base_col + 4));
    p.note_count = sqlite3_column_int(st, base_col + 5);
    p.attack_sec = static_cast<float>(sqlite3_column_double(st, base_col + 6));
    p.release_sec = static_cast<float>(sqlite3_column_double(st, base_col + 7));
    p.warmth_hz = static_cast<float>(sqlite3_column_double(st, base_col + 8));
    return PadSynth::sanitized(p);
}

// The eight MatchRules columns of service_groups, tasks and category_rules, always in this order.
#define LUCENT_RULE_COLS \
    "match_exe, match_title, match_url, match_package, except_exe, except_title, except_url, except_package"
#define LUCENT_RULE_PARAMS "?,?,?,?,?,?,?,?"
#define LUCENT_RULE_UPSERT \
    "match_exe=excluded.match_exe, match_title=excluded.match_title, match_url=excluded.match_url, " \
    "match_package=excluded.match_package, except_exe=excluded.except_exe, except_title=excluded.except_title, " \
    "except_url=excluded.except_url, except_package=excluded.except_package"
constexpr const char* kRuleColumns[8] = {"match_exe", "match_title", "match_url", "match_package",
                                         "except_exe", "except_title", "except_url", "except_package"};

MatchRules rules_from_cols(sqlite3_stmt* st, int base_col) {
    MatchRules r;
    r.exe = col_text(st, base_col + 0);
    r.title = col_text(st, base_col + 1);
    r.url = col_text(st, base_col + 2);
    r.package = col_text(st, base_col + 3);
    r.not_exe = col_text(st, base_col + 4);
    r.not_title = col_text(st, base_col + 5);
    r.not_url = col_text(st, base_col + 6);
    r.not_package = col_text(st, base_col + 7);
    return r;
}

void bind_rules(sqlite3_stmt* st, int base_idx, const MatchRules& r) {
    const std::string* fields[8] = {&r.exe, &r.title, &r.url, &r.package, &r.not_exe, &r.not_title, &r.not_url, &r.not_package};
    for (int i = 0; i < 8; ++i) bind_text(st, base_idx + i, *fields[i]);
}

} // namespace

SqliteStore::~SqliteStore() {
    close();
}

bool SqliteStore::open(const std::string& db_path, bool seed_if_empty) {
    std::lock_guard<std::mutex> lock(mu_);
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }

    const int rc = sqlite3_open_v2(
        db_path.c_str(),
        &db_,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
        nullptr);
    if (rc != SQLITE_OK) {
        last_error_ = db_ ? sqlite3_errmsg(db_) : "sqlite3_open_v2 failed";
        if (db_) {
            sqlite3_close(db_);
            db_ = nullptr;
        }
        return false;
    }

    sqlite3_busy_timeout(db_, 3000);
    exec_sql_locked("PRAGMA journal_mode=WAL;");
    exec_sql_locked("PRAGMA synchronous=NORMAL;");
    exec_sql_locked("PRAGMA foreign_keys=ON;");
    exec_sql_locked("PRAGMA cache_size=-4000;");
    exec_sql_locked("PRAGMA temp_store=MEMORY;");

    if (!init_schema_locked()) {
        return false;
    }

    if (seed_if_empty) {
        sqlite3_stmt* st = nullptr;
        int count = 0;
        if (sqlite3_prepare_v2(db_, "SELECT COUNT(*) FROM tasks;", -1, &st, nullptr) == SQLITE_OK) {
            if (sqlite3_step(st) == SQLITE_ROW) {
                count = sqlite3_column_int(st, 0);
            }
            sqlite3_finalize(st);
        }
        if (count == 0) {
            seed_defaults_locked();
        }
    }
    return true;
}

void SqliteStore::close() {
    std::lock_guard<std::mutex> lock(mu_);
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

bool SqliteStore::is_open() const noexcept {
    std::lock_guard<std::mutex> lock(mu_);
    return db_ != nullptr;
}

std::string SqliteStore::last_error() const {
    std::lock_guard<std::mutex> lock(mu_);
    return last_error_;
}

bool SqliteStore::exec_sql_locked(const char* sql) {
    if (!db_) return false;
    char* errmsg = nullptr;
    const int rc = sqlite3_exec(db_, sql, nullptr, nullptr, &errmsg);
    if (rc != SQLITE_OK) {
        last_error_ = errmsg ? errmsg : sqlite3_errmsg(db_);
        if (errmsg) sqlite3_free(errmsg);
        return false;
    }
    return true;
}

bool SqliteStore::init_schema_locked() {
    static const char* kSchemaSql = R"SQL(
        CREATE TABLE IF NOT EXISTS app_settings (
            id INTEGER PRIMARY KEY CHECK (id = 1),
            testing_mode INTEGER NOT NULL DEFAULT 0,
            sightline_enabled INTEGER NOT NULL DEFAULT 1,
            fullscreen_breakthrough INTEGER NOT NULL DEFAULT 1,
            off_duty INTEGER NOT NULL DEFAULT 0,
            cloudflare_sync_enabled INTEGER NOT NULL DEFAULT 0,
            opt_in_verify_default INTEGER NOT NULL DEFAULT 0,
            local_presence_default INTEGER NOT NULL DEFAULT 0,
            daily_reset_hour INTEGER NOT NULL DEFAULT 4,
            deep_work_cap_minutes INTEGER NOT NULL DEFAULT 240,
            pad_seed TEXT NOT NULL DEFAULT 'PAD-4F9A',
            pad_timbre INTEGER NOT NULL DEFAULT 0,
            pad_min_hz REAL NOT NULL DEFAULT 200.0,
            pad_max_hz REAL NOT NULL DEFAULT 500.0,
            pad_step_sec REAL NOT NULL DEFAULT 0.42,
            pad_notes INTEGER NOT NULL DEFAULT 4,
            pad_attack REAL NOT NULL DEFAULT 0.22,
            pad_release REAL NOT NULL DEFAULT 1.9,
            pad_warmth_hz REAL NOT NULL DEFAULT 600.0,
            repeat_days_mask INTEGER NOT NULL DEFAULT 0,
            last_completed_day TEXT NOT NULL DEFAULT '',
            allowed_apps TEXT NOT NULL DEFAULT ''
        );

        CREATE TABLE IF NOT EXISTS tasks (
            id TEXT PRIMARY KEY,
            start_time TEXT NOT NULL DEFAULT '16:30',
            end_time TEXT NOT NULL DEFAULT '17:30',
            duration_minutes INTEGER NOT NULL DEFAULT 60,
            title TEXT NOT NULL,
            definition_of_done TEXT NOT NULL DEFAULT '',
            context_cluster TEXT NOT NULL DEFAULT 'general',
            strictness INTEGER NOT NULL DEFAULT 2,
            bucket INTEGER NOT NULL DEFAULT 0,
            tiny_action TEXT NOT NULL DEFAULT '',
            launch_target TEXT NOT NULL DEFAULT '',
            opt_in_verify INTEGER NOT NULL DEFAULT 0,
            local_presence_check INTEGER NOT NULL DEFAULT 0,
            in_todays_three INTEGER NOT NULL DEFAULT 0,
            snooze_count INTEGER NOT NULL DEFAULT 0,
            completed INTEGER NOT NULL DEFAULT 0,
            active INTEGER NOT NULL DEFAULT 0,
            status TEXT NOT NULL DEFAULT 'scheduled',
            scheduled_epoch_s INTEGER NOT NULL DEFAULT 0,
            pad_seed TEXT NOT NULL DEFAULT 'PAD-4F9A',
            pad_timbre INTEGER NOT NULL DEFAULT 0,
            pad_min_hz REAL NOT NULL DEFAULT 200.0,
            pad_max_hz REAL NOT NULL DEFAULT 500.0,
            pad_step_sec REAL NOT NULL DEFAULT 0.42,
            pad_notes INTEGER NOT NULL DEFAULT 4,
            pad_attack REAL NOT NULL DEFAULT 0.22,
            pad_release REAL NOT NULL DEFAULT 1.9,
            pad_warmth_hz REAL NOT NULL DEFAULT 600.0,
            repeat_days_mask INTEGER NOT NULL DEFAULT 0,
            last_completed_day TEXT NOT NULL DEFAULT '',
            active_tiny INTEGER NOT NULL DEFAULT 0,
            start_date TEXT NOT NULL DEFAULT '',
            repeat_rule TEXT NOT NULL DEFAULT '',
            match_exe TEXT NOT NULL DEFAULT '',
            match_title TEXT NOT NULL DEFAULT '',
            match_url TEXT NOT NULL DEFAULT '',
            match_package TEXT NOT NULL DEFAULT '',
            except_exe TEXT NOT NULL DEFAULT '',
            except_title TEXT NOT NULL DEFAULT '',
            except_url TEXT NOT NULL DEFAULT '',
            except_package TEXT NOT NULL DEFAULT ''
        );

        CREATE TABLE IF NOT EXISTS task_exceptions (
            task_id TEXT NOT NULL,
            series_day TEXT NOT NULL,
            skipped INTEGER NOT NULL DEFAULT 0,
            day TEXT NOT NULL DEFAULT '',
            start_time TEXT NOT NULL DEFAULT '',
            duration_minutes INTEGER NOT NULL DEFAULT 0,
            PRIMARY KEY (task_id, series_day)
        );

        CREATE TABLE IF NOT EXISTS task_completions (
            task_id TEXT NOT NULL,
            day_bucket TEXT NOT NULL,
            PRIMARY KEY (task_id, day_bucket)
        );

        CREATE TABLE IF NOT EXISTS habit_triggers (
            id TEXT PRIMARY KEY,
            task_id TEXT NOT NULL DEFAULT '',
            title TEXT NOT NULL,
            tiny_action TEXT NOT NULL DEFAULT '',
            launch_target TEXT NOT NULL DEFAULT '',
            trigger_type INTEGER NOT NULL DEFAULT 0,
            trigger_spec TEXT NOT NULL DEFAULT '',
            strictness INTEGER NOT NULL DEFAULT 1,
            bucket INTEGER NOT NULL DEFAULT 0,
            duration_minutes INTEGER NOT NULL DEFAULT 5,
            enabled INTEGER NOT NULL DEFAULT 1,
            last_fired_epoch_s INTEGER NOT NULL DEFAULT 0,
            pad_seed TEXT NOT NULL DEFAULT 'PAD-9B12',
            pad_timbre INTEGER NOT NULL DEFAULT 1,
            pad_min_hz REAL NOT NULL DEFAULT 200.0,
            pad_max_hz REAL NOT NULL DEFAULT 500.0,
            pad_step_sec REAL NOT NULL DEFAULT 0.42,
            pad_notes INTEGER NOT NULL DEFAULT 4,
            pad_attack REAL NOT NULL DEFAULT 0.22,
            pad_release REAL NOT NULL DEFAULT 1.9,
            pad_warmth_hz REAL NOT NULL DEFAULT 600.0,
            repeat_days_mask INTEGER NOT NULL DEFAULT 0,
            last_completed_day TEXT NOT NULL DEFAULT '',
            allowed_apps TEXT NOT NULL DEFAULT ''
        );

        CREATE TABLE IF NOT EXISTS shelf_items (
            id TEXT PRIMARY KEY,
            shelf_kind INTEGER NOT NULL DEFAULT 0,
            title TEXT NOT NULL,
            est_minutes INTEGER NOT NULL DEFAULT 25,
            energy_level TEXT NOT NULL DEFAULT 'Med',
            progress_cursor TEXT NOT NULL DEFAULT '',
            launch_target TEXT NOT NULL DEFAULT '',
            tiny_action TEXT NOT NULL DEFAULT '',
            completed INTEGER NOT NULL DEFAULT 0
        );

        CREATE TABLE IF NOT EXISTS service_groups (
            id TEXT PRIMARY KEY,
            name TEXT NOT NULL,
            daily_limit_sec INTEGER NOT NULL DEFAULT 900,
            sitting_limit_sec INTEGER NOT NULL DEFAULT 300,
            cooldown_sec INTEGER NOT NULL DEFAULT 1800,
            reset_hour_local INTEGER NOT NULL DEFAULT 4,
            exempt_when_on_task INTEGER NOT NULL DEFAULT 0,
            checkin_every_sec INTEGER NOT NULL DEFAULT 0,
            match_exe TEXT NOT NULL DEFAULT '',
            match_title TEXT NOT NULL DEFAULT '',
            match_url TEXT NOT NULL DEFAULT '',
            match_package TEXT NOT NULL DEFAULT '',
            except_exe TEXT NOT NULL DEFAULT '',
            except_title TEXT NOT NULL DEFAULT '',
            except_url TEXT NOT NULL DEFAULT '',
            except_package TEXT NOT NULL DEFAULT ''
        );

        CREATE TABLE IF NOT EXISTS usage_spans (
            span_id TEXT PRIMARY KEY,
            service_id TEXT NOT NULL,
            device_id TEXT NOT NULL,
            day_bucket TEXT NOT NULL,
            start_epoch_s INTEGER NOT NULL,
            end_epoch_s INTEGER NOT NULL,
            contextual_exempt INTEGER NOT NULL DEFAULT 0,
            match_kind TEXT NOT NULL DEFAULT '',
            match_text TEXT NOT NULL DEFAULT '',
            match_app TEXT NOT NULL DEFAULT ''
        );
        CREATE INDEX IF NOT EXISTS idx_usage_spans_svc_day ON usage_spans(service_id, day_bucket);

        CREATE TABLE IF NOT EXISTS decision_cache (
            cache_key TEXT PRIMARY KEY,
            context_cluster TEXT NOT NULL,
            target TEXT NOT NULL,
            verdict INTEGER NOT NULL,
            confidence REAL NOT NULL,
            source TEXT NOT NULL,
            category TEXT NOT NULL,
            pinned INTEGER NOT NULL DEFAULT 0
        );

        CREATE TABLE IF NOT EXISTS activity_slices (
            bucket_ts INTEGER PRIMARY KEY,
            app_id TEXT NOT NULL,
            category TEXT NOT NULL,
            key_count INTEGER NOT NULL DEFAULT 0,
            mouse_meters REAL NOT NULL DEFAULT 0.0
        );

        CREATE TABLE IF NOT EXISTS activity_events (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            day_bucket TEXT NOT NULL,
            start_epoch_s INTEGER NOT NULL,
            end_epoch_s INTEGER NOT NULL,
            app_exe TEXT NOT NULL,
            window_title TEXT NOT NULL,
            domain TEXT NOT NULL DEFAULT '',
            url TEXT NOT NULL DEFAULT '',
            category TEXT NOT NULL DEFAULT 'Uncategorized',
            bucket INTEGER NOT NULL DEFAULT 0,
            is_afk INTEGER NOT NULL DEFAULT 0
        );
        CREATE INDEX IF NOT EXISTS idx_activity_day_start ON activity_events(day_bucket, start_epoch_s);
        CREATE INDEX IF NOT EXISTS idx_activity_app ON activity_events(day_bucket, app_exe);
        CREATE INDEX IF NOT EXISTS idx_activity_domain ON activity_events(day_bucket, domain);

        CREATE TABLE IF NOT EXISTS category_rules (
            id TEXT PRIMARY KEY,
            category TEXT NOT NULL,
            bucket INTEGER NOT NULL DEFAULT 0,
            priority INTEGER NOT NULL DEFAULT 100,
            match_exe TEXT NOT NULL DEFAULT '',
            match_title TEXT NOT NULL DEFAULT '',
            match_url TEXT NOT NULL DEFAULT '',
            match_package TEXT NOT NULL DEFAULT '',
            except_exe TEXT NOT NULL DEFAULT '',
            except_title TEXT NOT NULL DEFAULT '',
            except_url TEXT NOT NULL DEFAULT '',
            except_package TEXT NOT NULL DEFAULT ''
        );

        CREATE TABLE IF NOT EXISTS session_logs (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            day_bucket TEXT NOT NULL,
            started_epoch_s INTEGER NOT NULL,
            ended_epoch_s INTEGER NOT NULL,
            duration_sec INTEGER NOT NULL,
            title TEXT NOT NULL,
            bucket INTEGER NOT NULL DEFAULT 0,
            strictness INTEGER NOT NULL DEFAULT 1,
            tiny_mode INTEGER NOT NULL DEFAULT 0,
            completed INTEGER NOT NULL DEFAULT 1,
            source_kind TEXT NOT NULL DEFAULT 'block',
            extended_from_tiny INTEGER NOT NULL DEFAULT 0
        );
        CREATE INDEX IF NOT EXISTS idx_session_logs_day ON session_logs(day_bucket);

        CREATE TABLE IF NOT EXISTS milestone_events (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            day_bucket TEXT NOT NULL,
            epoch_s INTEGER NOT NULL,
            kind TEXT NOT NULL,
            title TEXT NOT NULL,
            detail TEXT NOT NULL DEFAULT ''
        );
        CREATE INDEX IF NOT EXISTS idx_milestone_events_day ON milestone_events(day_bucket);

        CREATE TABLE IF NOT EXISTS telemetry_state (
            id INTEGER PRIMARY KEY CHECK (id = 1),
            day_bucket TEXT NOT NULL DEFAULT '',
            mouse_meters_today REAL NOT NULL DEFAULT 0.0,
            mouse_meters_total REAL NOT NULL DEFAULT 0.0,
            keystrokes_today INTEGER NOT NULL DEFAULT 0,
            keystrokes_total INTEGER NOT NULL DEFAULT 0,
            clicks_today INTEGER NOT NULL DEFAULT 0,
            clicks_total INTEGER NOT NULL DEFAULT 0,
            shipped_blocks_total INTEGER NOT NULL DEFAULT 0,
            focus_seconds_today INTEGER NOT NULL DEFAULT 0,
            key_heat_csv TEXT NOT NULL DEFAULT '',
            mouse_grid_csv TEXT NOT NULL DEFAULT ''
        );

        CREATE TABLE IF NOT EXISTS emergency_exits (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            timestamp TEXT NOT NULL,
            task_title TEXT NOT NULL,
            justification TEXT NOT NULL,
            escalated INTEGER NOT NULL DEFAULT 0,
            reflection TEXT NOT NULL DEFAULT ''
        );

        CREATE TABLE IF NOT EXISTS fired_reminders (
            key TEXT PRIMARY KEY,
            fired_epoch_s INTEGER NOT NULL
        );

        INSERT OR IGNORE INTO app_settings (id) VALUES (1);
        INSERT OR IGNORE INTO telemetry_state (id) VALUES (1);
    )SQL";

    if (!exec_sql_locked(kSchemaSql)) return false;
    // Safe forward migrations for existing DBs
    exec_sql_locked("ALTER TABLE app_settings ADD COLUMN mouse_cpi REAL NOT NULL DEFAULT 800.0;");
    exec_sql_locked("ALTER TABLE app_settings ADD COLUMN close_to_tray INTEGER NOT NULL DEFAULT 1;");
    exec_sql_locked("ALTER TABLE app_settings ADD COLUMN win_x INTEGER NOT NULL DEFAULT -1;");
    exec_sql_locked("ALTER TABLE app_settings ADD COLUMN win_y INTEGER NOT NULL DEFAULT -1;");
    exec_sql_locked("ALTER TABLE app_settings ADD COLUMN win_w INTEGER NOT NULL DEFAULT 1040;");
    exec_sql_locked("ALTER TABLE app_settings ADD COLUMN win_h INTEGER NOT NULL DEFAULT 700;");
    exec_sql_locked("ALTER TABLE emergency_exits ADD COLUMN reflection TEXT NOT NULL DEFAULT '';");
    exec_sql_locked("ALTER TABLE tasks ADD COLUMN repeat_days_mask INTEGER NOT NULL DEFAULT 0;");
    exec_sql_locked("ALTER TABLE tasks ADD COLUMN last_completed_day TEXT NOT NULL DEFAULT '';");
    exec_sql_locked("ALTER TABLE tasks ADD COLUMN active_tiny INTEGER NOT NULL DEFAULT 0;");
    exec_sql_locked("ALTER TABLE app_settings ADD COLUMN win_maximized INTEGER NOT NULL DEFAULT 0;");
    exec_sql_locked("ALTER TABLE app_settings ADD COLUMN activity_tracking_enabled INTEGER NOT NULL DEFAULT 1;");
    exec_sql_locked("ALTER TABLE app_settings ADD COLUMN guard_enforcement_enabled INTEGER NOT NULL DEFAULT 1;");
    exec_sql_locked("ALTER TABLE app_settings ADD COLUMN afk_threshold_sec INTEGER NOT NULL DEFAULT 180;");
    exec_sql_locked("ALTER TABLE app_settings ADD COLUMN consistency_window_days INTEGER NOT NULL DEFAULT 20;");
    exec_sql_locked("ALTER TABLE app_settings ADD COLUMN consistency_target_pct INTEGER NOT NULL DEFAULT 75;");
    exec_sql_locked("ALTER TABLE app_settings ADD COLUMN daily_baseline_minutes INTEGER NOT NULL DEFAULT 15;");
    exec_sql_locked("ALTER TABLE session_logs ADD COLUMN source_kind TEXT NOT NULL DEFAULT 'block';");
    exec_sql_locked("ALTER TABLE session_logs ADD COLUMN extended_from_tiny INTEGER NOT NULL DEFAULT 0;");
    exec_sql_locked("ALTER TABLE telemetry_state ADD COLUMN move_grid_blob BLOB;");
    exec_sql_locked("ALTER TABLE telemetry_state ADD COLUMN click_grid_blob BLOB;");
    // All-time clicks were never stored: start from the click heatmap, which holds every click with a
    // screen point since it began, or today's count if that is higher
    if (exec_sql_locked("ALTER TABLE telemetry_state ADD COLUMN clicks_total INTEGER NOT NULL DEFAULT 0;")) {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT click_grid_blob, clicks_today FROM telemetry_state WHERE id=1;", -1, &st, nullptr) == SQLITE_OK) {
            if (sqlite3_step(st) == SQLITE_ROW) {
                double sum = 0.0;
                const auto* b = static_cast<const unsigned char*>(sqlite3_column_blob(st, 0));
                const int cells = sqlite3_column_bytes(st, 0) / static_cast<int>(sizeof(float));
                for (int i = 0; b && i < cells; ++i) {
                    float v = 0.0f;
                    std::memcpy(&v, b + static_cast<size_t>(i) * sizeof(float), sizeof(float));
                    if (v > 0.0f) sum += v;
                }
                const int64_t total = std::max<int64_t>(std::llround(sum), sqlite3_column_int64(st, 1));
                sqlite3_finalize(st);
                st = nullptr;
                const std::string up = "UPDATE telemetry_state SET clicks_total=" + std::to_string(total) + " WHERE id=1;";
                exec_sql_locked(up.c_str());
            }
            if (st) sqlite3_finalize(st);
        }
    }
    exec_sql_locked("ALTER TABLE tasks ADD COLUMN start_date TEXT NOT NULL DEFAULT '';");
    exec_sql_locked("ALTER TABLE service_groups ADD COLUMN checkin_every_sec INTEGER NOT NULL DEFAULT 0;");
    // Added together with start_date: only a database from before repeat rules gets this column now
    if (exec_sql_locked("ALTER TABLE tasks ADD COLUMN repeat_rule TEXT NOT NULL DEFAULT '';")) {
        migrate_task_schedules_locked(static_cast<int64_t>(std::time(nullptr)));
    }
    exec_sql_locked("ALTER TABLE usage_spans ADD COLUMN match_kind TEXT NOT NULL DEFAULT '';");
    exec_sql_locked("ALTER TABLE usage_spans ADD COLUMN match_text TEXT NOT NULL DEFAULT '';");
    exec_sql_locked("ALTER TABLE usage_spans ADD COLUMN match_app TEXT NOT NULL DEFAULT '';");
    for (const char* table : {"service_groups", "tasks", "category_rules"}) {
        for (const char* col : kRuleColumns) {
            const std::string add = std::string("ALTER TABLE ") + table + " ADD COLUMN " + col + " TEXT NOT NULL DEFAULT '';";
            exec_sql_locked(add.c_str());
        }
    }
    migrate_match_rules_locked();
    exec_sql_locked("DROP TABLE IF EXISTS service_mappings;"); // never used
    return true;
}

std::vector<std::string> SqliteStore::column_names_locked(const char* table) const {
    std::vector<std::string> out;
    sqlite3_stmt* st = nullptr;
    const std::string sql = std::string("PRAGMA table_info(") + table + ");";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return out;
    while (sqlite3_step(st) == SQLITE_ROW) out.push_back(col_text(st, 1));
    sqlite3_finalize(st);
    return out;
}

void SqliteStore::migrate_match_rules_locked() {
    using Apps = std::vector<std::string>;
    struct Source {
        const char* table;
        std::vector<const char*> old_columns; // free text: read, converted, then dropped
        MatchRules (*convert)(const std::string& a, const std::string& b, const Apps& seen);
    };
    static const Source kSources[] = {
        {"service_groups", {"links_summary", "name"}, [](const std::string& links, const std::string& name, const Apps& seen) {
             return rule_match::from_service_links(links.empty() ? name : links, seen);
         }},
        {"tasks", {"allowed_apps"}, [](const std::string& list, const std::string&, const Apps& seen) {
             return rule_match::from_allowed_apps(list, seen);
         }},
        {"category_rules", {"pattern", "match_field"}, [](const std::string& pattern, const std::string& field, const Apps& seen) {
             return rule_match::from_category_pattern(pattern, field, seen);
         }}};

    std::optional<Apps> seen; // read once, and only when something is left to convert
    for (const Source& src : kSources) {
        const auto cols = column_names_locked(src.table);
        if (std::find(cols.begin(), cols.end(), src.old_columns[0]) == cols.end()) continue;

        sqlite3_stmt* st = nullptr;
        if (!seen) {
            // Real app names from activity history restore the case of an app typed in lowercase
            seen.emplace();
            if (sqlite3_prepare_v2(db_, "SELECT DISTINCT app_exe FROM activity_events WHERE is_afk=0 AND app_exe LIKE '%.%' ORDER BY app_exe;",
                                   -1, &st, nullptr) == SQLITE_OK) {
                while (sqlite3_step(st) == SQLITE_ROW) seen->push_back(col_text(st, 0));
                sqlite3_finalize(st);
            }
        }

        struct Row { std::string id, a, b; };
        std::vector<Row> rows;
        const std::string sel = std::string("SELECT id, ") + src.old_columns[0] +
                                (src.old_columns.size() > 1 ? std::string(", ") + src.old_columns[1] : ", ''") + " FROM " + src.table + ";";
        if (sqlite3_prepare_v2(db_, sel.c_str(), -1, &st, nullptr) != SQLITE_OK) continue;
        while (sqlite3_step(st) == SQLITE_ROW) rows.push_back(Row{col_text(st, 0), col_text(st, 1), col_text(st, 2)});
        sqlite3_finalize(st);

        exec_sql_locked("BEGIN IMMEDIATE;");
        std::string upd = std::string("UPDATE ") + src.table + " SET ";
        for (size_t i = 0; i < 8; ++i) upd += std::string(i ? ", " : "") + kRuleColumns[i] + "=?";
        upd += " WHERE id=?;";
        bool ok = sqlite3_prepare_v2(db_, upd.c_str(), -1, &st, nullptr) == SQLITE_OK;
        if (ok) {
            for (const Row& r : rows) {
                sqlite3_reset(st);
                bind_rules(st, 1, src.convert(r.a, r.b, *seen));
                bind_text(st, 9, r.id);
                ok = ok && sqlite3_step(st) == SQLITE_DONE;
            }
            sqlite3_finalize(st);
        }
        for (const char* col : src.old_columns) {
            if (std::strcmp(col, "name") == 0) continue; // a service's name stays
            const std::string drop = std::string("ALTER TABLE ") + src.table + " DROP COLUMN " + col + ";";
            ok = ok && exec_sql_locked(drop.c_str());
        }
        exec_sql_locked(ok ? "COMMIT;" : "ROLLBACK;");
    }
}

// Weekday masks become weekly RRULEs, and every one-off block gets the date it would next run:
// its scheduled instant, the day it was completed, or the next time its start comes round.
void SqliteStore::migrate_task_schedules_locked(int64_t now_epoch_s) {
    struct Row { std::string id, start_time, last_done; int64_t sched = 0; int mask = 0; bool completed = false; };
    std::vector<Row> rows;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT id, start_time, scheduled_epoch_s, repeat_days_mask, completed, last_completed_day FROM tasks;",
                           -1, &st, nullptr) != SQLITE_OK) return;
    while (sqlite3_step(st) == SQLITE_ROW) {
        Row r;
        r.id = col_text(st, 0);
        r.start_time = col_text(st, 1);
        r.sched = sqlite3_column_int64(st, 2);
        r.mask = sqlite3_column_int(st, 3) & 0x7F;
        r.completed = sqlite3_column_int(st, 4) != 0;
        r.last_done = col_text(st, 5);
        rows.push_back(std::move(r));
    }
    sqlite3_finalize(st);
    if (rows.empty()) return;

    const int64_t today = local_day_of(now_epoch_s);
    exec_sql_locked("BEGIN IMMEDIATE;");
    if (sqlite3_prepare_v2(db_, "UPDATE tasks SET repeat_rule=?, start_date=?, start_time=?, scheduled_epoch_s=0 WHERE id=?;",
                           -1, &st, nullptr) != SQLITE_OK) {
        exec_sql_locked("ROLLBACK;");
        return;
    }
    for (const Row& r : rows) {
        std::string rule, date, start = r.start_time;
        if (r.mask == 0x7F) {
            rule = format_rrule(RepeatRule::daily(), kNoDay);
        } else if (r.mask != 0) {
            rule = format_rrule(RepeatRule::weekly(static_cast<uint8_t>(r.mask)), kNoDay);
        } else if (r.sched > 0) {
            const std::tm tm = local_tm(r.sched);
            date = day_key(local_day_of(r.sched));
            start = hhmm_of(tm.tm_hour * 60 + tm.tm_min);
        } else {
            int64_t done_day = 0;
            const int m = std::max(0, minute_of_day(r.start_time));
            if (r.completed) date = parse_day_key(r.last_done, done_day) ? r.last_done : day_key(today);
            else date = day_key(local_epoch_at(today, m) > now_epoch_s - 60 ? today : today + 1);
        }
        sqlite3_reset(st);
        bind_text(st, 1, rule);
        bind_text(st, 2, date);
        bind_text(st, 3, start);
        bind_text(st, 4, r.id);
        sqlite3_step(st);
    }
    sqlite3_finalize(st);
    exec_sql_locked("COMMIT;");
}

void SqliteStore::seed_defaults_locked() {
    // Seed starter v2 Tasks (Work + Hobby + Intentional Fun)
    const char* seed_tasks = R"SQL(
        INSERT OR IGNORE INTO tasks (
            id, start_time, end_time, duration_minutes, title, definition_of_done,
            context_cluster, strictness, bucket, tiny_action, launch_target,
            opt_in_verify, local_presence_check, in_todays_three, completed, active, status,
            pad_seed, pad_timbre
        ) VALUES
        ('t1', '14:00', '15:15', 75, 'SQLite Cache Layer', 'Pass cache unit tests',
         'coding', 2, 0, 'Open core_tests.cpp (5m)', 'https://sqlite.org/wal.html',
         0, 0, 1, 1, 0, 'completed', 'PAD-1A8B', 2),
        ('t2', '16:30', '17:30', 60, 'Study Physics — Ch.4 Dynamics', 'Solve 3 dynamics problems in notes',
         'physics', 3, 0, 'Write Problem 1 variables (5m)', 'https://ocw.mit.edu',
         1, 1, 1, 0, 1, 'active', 'PAD-4F9A', 0),
        ('t3', '19:30', '20:00', 30, 'Blender Donut Pt.4', 'Finish icing mesh',
         'hobby', 1, 1, 'Open Blender & add 1 mesh (5m)', 'https://www.blender.org',
         0, 0, 1, 0, 0, 'scheduled', 'PAD-2D8E', 3),
        ('t4', '21:00', '21:24', 24, 'Frieren · Ep 12 (24m)', 'Enjoy guilt-free',
         'fun', 1, 2, 'Watch first 5 min', 'https://www.crunchyroll.com',
         0, 0, 0, 0, 0, 'scheduled', 'PAD-C710', 2);

        INSERT OR IGNORE INTO habit_triggers (
            id, task_id, title, tiny_action, launch_target, trigger_type, trigger_spec,
            strictness, bucket, duration_minutes, enabled, pad_seed, pad_timbre
        ) VALUES
        ('h1', '', 'Morning Today''s 3 & Water', 'Pick 3 tasks + drink water (2m)', '', 1, 'First PC unlock', 1, 0, 5, 1, 'PAD-7C21', 0),
        ('h2', '', 'Vitamin D & 2m Stretch', 'Stand up & stretch shoulders (2m)', '', 3, 'After Focus Block', 1, 0, 5, 1, 'PAD-9B12', 1),
        ('h3', '', 'Desk Re-Entry Check-In', 'Resume or pick a 5m tiny step', '', 2, 'Return from >15m idle', 1, 0, 5, 1, 'PAD-5E10', 2),
        ('h4', '', 'Evening Guitar Warmup', 'Play 1 chord progression (5m)', 'https://www.justinguitar.com', 4, 'Home Wi-Fi (Android)', 1, 1, 15, 1, 'PAD-3A94', 3);

        INSERT OR IGNORE INTO shelf_items (
            id, shelf_kind, title, est_minutes, energy_level, progress_cursor, launch_target, tiny_action
        ) VALUES
        ('s1', 0, 'Organize Photo Backups', 20, 'Low', '', 'explorer.exe', 'Sort 1 folder (5m)'),
        ('s2', 0, 'Clean SQLite Unit Tests', 30, 'Med', '40%', '', 'Open test file (5m)'),
        ('s3', 1, 'Frieren: Beyond Journey''s End', 24, 'Low', 'Ep 12', 'https://www.crunchyroll.com', 'Watch first 5m'),
        ('s4', 1, 'Dungeon Meshi', 24, 'Low', 'Ep 7', 'https://www.netflix.com', 'Watch first 5m'),
        ('s5', 2, 'Hollow Knight', 35, 'Med', '', 'steam://rungameid/367520', 'Open title screen (5m)'),
        ('s6', 2, 'Hades II', 25, 'Med', 'Run 14', 'steam://rungameid/1145350', 'Play 1 room (5m)'),
        ('s7', 3, 'Blender Donut Pt.4', 30, 'Med', 'Pt.4', 'https://www.blender.org', 'Add 1 mesh (5m)'),
        ('s8', 3, 'Guitar Chord Changes', 15, 'Low', 'Day 6', 'https://www.justinguitar.com', 'Play 1 chord (2m)');

        INSERT OR IGNORE INTO service_groups (
            id, name, match_url, match_package, daily_limit_sec, sitting_limit_sec, cooldown_sec, reset_hour_local, exempt_when_on_task
        ) VALUES
        ('svc_x', 'X / Twitter', '^https://(www\.)?x\.com/', '^com\.twitter\.android$', 900, 300, 1800, 4, 0),
        ('svc_shorts', 'Short-Form Video', '^https://(www\.)?(tiktok\.com|youtube\.com/shorts|instagram\.com/reels)', '', 1200, 300, 1800, 4, 0),
        ('svc_yt', 'YouTube Drift', '^https://(www\.)?youtube\.com/', '^com\.google\.android\.youtube$', 1800, 900, 1200, 4, 1),
        ('svc_reddit', 'Reddit', '^https://(www\.)?reddit\.com/', '^com\.reddit\.frontpage$', 900, 300, 1800, 4, 0);
    )SQL";
    exec_sql_locked(seed_tasks);
}

std::vector<TaskBlock> SqliteStore::list_tasks() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<TaskBlock> out;
    if (!db_) return out;

    const char* sql =
        "SELECT id, start_time, end_time, duration_minutes, title, definition_of_done, "
        "context_cluster, strictness, bucket, tiny_action, launch_target, opt_in_verify, "
        "local_presence_check, in_todays_three, snooze_count, completed, active, status, "
        "scheduled_epoch_s, pad_seed, pad_timbre, pad_min_hz, pad_max_hz, pad_step_sec, "
        "pad_notes, pad_attack, pad_release, pad_warmth_hz, "
        "repeat_days_mask, last_completed_day, active_tiny, start_date, repeat_rule, " LUCENT_RULE_COLS
        " FROM tasks ORDER BY start_time ASC, id ASC;";

    std::unordered_map<std::string, std::vector<TaskException>> exceptions;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT task_id, series_day, skipped, day, start_time, duration_minutes "
                                "FROM task_exceptions ORDER BY series_day;", -1, &st, nullptr) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            TaskException e{};
            e.series_day = col_text(st, 1);
            e.skipped = sqlite3_column_int(st, 2) != 0;
            e.day = col_text(st, 3);
            e.start_time = col_text(st, 4);
            e.duration_minutes = sqlite3_column_int(st, 5);
            exceptions[col_text(st, 0)].push_back(std::move(e));
        }
        sqlite3_finalize(st);
    }

    st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return out;

    while (sqlite3_step(st) == SQLITE_ROW) {
        TaskBlock t{};
        t.id = col_text(st, 0);
        t.start_time = col_text(st, 1);
        t.end_time = col_text(st, 2);
        t.duration_minutes = sqlite3_column_int(st, 3);
        t.title = col_text(st, 4);
        t.definition_of_done = col_text(st, 5);
        t.context_cluster = col_text(st, 6);
        t.strictness = static_cast<Strictness>(sqlite3_column_int(st, 7));
        t.bucket = static_cast<LifeBucket>(sqlite3_column_int(st, 8));
        t.tiny_action = col_text(st, 9);
        t.launch_target = col_text(st, 10);
        t.opt_in_verify = sqlite3_column_int(st, 11) != 0;
        t.local_presence_check = sqlite3_column_int(st, 12) != 0;
        t.in_todays_three = sqlite3_column_int(st, 13) != 0;
        t.snooze_count = sqlite3_column_int(st, 14);
        t.completed = sqlite3_column_int(st, 15) != 0;
        t.active = sqlite3_column_int(st, 16) != 0;
        t.status = col_text(st, 17);
        t.scheduled_epoch_s = sqlite3_column_int64(st, 18);
        t.pad = pad_from_cols(st, 19);
        t.last_completed_day = col_text(st, 29);
        t.active_tiny = sqlite3_column_int(st, 30) != 0;
        t.start_date = col_text(st, 31);
        if (!parse_rrule(col_text(st, 32), t.repeat)) t.repeat = RepeatRule{};
        t.allowed = rules_from_cols(st, 33);
        if (auto it = exceptions.find(t.id); it != exceptions.end()) t.exceptions = std::move(it->second);
        out.push_back(std::move(t));
    }
    sqlite3_finalize(st);
    return out;
}

std::optional<TaskBlock> SqliteStore::get_task(const std::string& id) const {
    auto all = list_tasks();
    for (auto& t : all) {
        if (t.id == id) return t;
    }
    return std::nullopt;
}

bool SqliteStore::upsert_task(const TaskBlock& task) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    const PadConfig p = PadSynth::sanitized(task.pad);
    const std::string id = task.id.empty() ? generate_id("t") : task.id;

    const char* sql =
        "INSERT INTO tasks ("
        "id, start_time, end_time, duration_minutes, title, definition_of_done, "
        "context_cluster, strictness, bucket, tiny_action, launch_target, opt_in_verify, "
        "local_presence_check, in_todays_three, snooze_count, completed, active, status, "
        "scheduled_epoch_s, pad_seed, pad_timbre, pad_min_hz, pad_max_hz, pad_step_sec, "
        "pad_notes, pad_attack, pad_release, pad_warmth_hz, "
        "repeat_days_mask, last_completed_day, start_date, repeat_rule, " LUCENT_RULE_COLS
        ") VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?," LUCENT_RULE_PARAMS ") "
        "ON CONFLICT(id) DO UPDATE SET "
        "start_time=excluded.start_time, end_time=excluded.end_time, duration_minutes=excluded.duration_minutes, "
        "title=excluded.title, definition_of_done=excluded.definition_of_done, context_cluster=excluded.context_cluster, "
        "strictness=excluded.strictness, bucket=excluded.bucket, tiny_action=excluded.tiny_action, "
        "launch_target=excluded.launch_target, opt_in_verify=excluded.opt_in_verify, "
        "local_presence_check=excluded.local_presence_check, in_todays_three=excluded.in_todays_three, "
        "snooze_count=excluded.snooze_count, completed=excluded.completed, active=excluded.active, "
        "status=excluded.status, scheduled_epoch_s=excluded.scheduled_epoch_s, "
        "pad_seed=excluded.pad_seed, pad_timbre=excluded.pad_timbre, pad_min_hz=excluded.pad_min_hz, "
        "pad_max_hz=excluded.pad_max_hz, pad_step_sec=excluded.pad_step_sec, pad_notes=excluded.pad_notes, "
        "pad_attack=excluded.pad_attack, pad_release=excluded.pad_release, pad_warmth_hz=excluded.pad_warmth_hz, "
        "repeat_days_mask=excluded.repeat_days_mask, last_completed_day=excluded.last_completed_day, "
        "start_date=excluded.start_date, repeat_rule=excluded.repeat_rule, " LUCENT_RULE_UPSERT ";";

    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
        last_error_ = sqlite3_errmsg(db_);
        return false;
    }
    exec_sql_locked("BEGIN IMMEDIATE;");

    bind_text(st, 1, id);
    bind_text(st, 2, task.start_time);
    bind_text(st, 3, task.end_time);
    sqlite3_bind_int(st, 4, std::max(1, task.duration_minutes));
    bind_text(st, 5, task.title);
    bind_text(st, 6, task.definition_of_done);
    bind_text(st, 7, task.context_cluster);
    sqlite3_bind_int(st, 8, static_cast<int>(task.strictness));
    sqlite3_bind_int(st, 9, static_cast<int>(task.bucket));
    bind_text(st, 10, task.tiny_action);
    bind_text(st, 11, task.launch_target);
    sqlite3_bind_int(st, 12, task.opt_in_verify ? 1 : 0);
    sqlite3_bind_int(st, 13, task.local_presence_check ? 1 : 0);
    sqlite3_bind_int(st, 14, task.in_todays_three ? 1 : 0);
    sqlite3_bind_int(st, 15, task.snooze_count);
    sqlite3_bind_int(st, 16, task.completed ? 1 : 0);
    sqlite3_bind_int(st, 17, task.active ? 1 : 0);
    bind_text(st, 18, task.status.empty() ? "scheduled" : task.status);
    sqlite3_bind_int64(st, 19, task.scheduled_epoch_s);
    bind_text(st, 20, p.seed);
    sqlite3_bind_int(st, 21, static_cast<int>(p.timbre));
    sqlite3_bind_double(st, 22, p.min_hz);
    sqlite3_bind_double(st, 23, p.max_hz);
    sqlite3_bind_double(st, 24, p.step_sec);
    sqlite3_bind_int(st, 25, p.note_count);
    sqlite3_bind_double(st, 26, p.attack_sec);
    sqlite3_bind_double(st, 27, p.release_sec);
    sqlite3_bind_double(st, 28, p.warmth_hz);
    sqlite3_bind_int(st, 29, 0); // repeat_days_mask: superseded by repeat_rule
    bind_text(st, 30, task.last_completed_day);
    bind_text(st, 31, task.start_date);
    bind_text(st, 32, format_rrule(task.repeat, task_first_day(task)));
    bind_rules(st, 33, task.allowed);

    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if (!ok) last_error_ = sqlite3_errmsg(db_);
    sqlite3_finalize(st);

    // The block's one-day changes are saved with it, replacing what was stored
    if (ok && sqlite3_prepare_v2(db_, "DELETE FROM task_exceptions WHERE task_id=?;", -1, &st, nullptr) == SQLITE_OK) {
        bind_text(st, 1, id);
        ok = sqlite3_step(st) == SQLITE_DONE;
        sqlite3_finalize(st);
    }
    if (ok && task_is_repeating(task) && !task.exceptions.empty() &&
        sqlite3_prepare_v2(db_, "INSERT OR REPLACE INTO task_exceptions (task_id, series_day, skipped, day, start_time, "
                                "duration_minutes) VALUES (?,?,?,?,?,?);", -1, &st, nullptr) == SQLITE_OK) {
        for (const auto& e : task.exceptions) {
            sqlite3_reset(st);
            bind_text(st, 1, id);
            bind_text(st, 2, e.series_day);
            sqlite3_bind_int(st, 3, e.skipped ? 1 : 0);
            bind_text(st, 4, e.day);
            bind_text(st, 5, e.start_time);
            sqlite3_bind_int(st, 6, std::max(0, e.duration_minutes));
            if (sqlite3_step(st) != SQLITE_DONE) { ok = false; break; }
        }
        sqlite3_finalize(st);
    }
    exec_sql_locked(ok ? "COMMIT;" : "ROLLBACK;");
    return ok;
}

bool SqliteStore::delete_task(const std::string& id) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    sqlite3_stmt* st = nullptr;
    // Completion history stays, so an undone delete keeps its ticks
    if (sqlite3_prepare_v2(db_, "DELETE FROM task_exceptions WHERE task_id=?;", -1, &st, nullptr) == SQLITE_OK) {
        bind_text(st, 1, id);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    if (sqlite3_prepare_v2(db_, "DELETE FROM tasks WHERE id=?;", -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, id);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

std::unordered_set<std::string> SqliteStore::list_task_completions(const std::string& from_bucket,
                                                                   const std::string& to_bucket) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::unordered_set<std::string> out;
    if (!db_) return out;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT task_id, day_bucket FROM task_completions WHERE day_bucket >= ? AND day_bucket <= ?;",
                           -1, &st, nullptr) != SQLITE_OK) return out;
    bind_text(st, 1, from_bucket);
    bind_text(st, 2, to_bucket);
    while (sqlite3_step(st) == SQLITE_ROW) out.insert(col_text(st, 0) + "|" + col_text(st, 1));
    sqlite3_finalize(st);
    return out;
}

bool SqliteStore::set_task_completed(const std::string& id, bool completed) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    sqlite3_stmt* st = nullptr;
    const char* sql = "UPDATE tasks SET completed=?, active=CASE WHEN ?=1 THEN 0 ELSE active END, status=? WHERE id=?;";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int(st, 1, completed ? 1 : 0);
    sqlite3_bind_int(st, 2, completed ? 1 : 0);
    bind_text(st, 3, completed ? "completed" : "scheduled");
    bind_text(st, 4, id);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool SqliteStore::mark_task_completed_for_day(const std::string& id, const std::string& day_bucket) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    sqlite3_stmt* st = nullptr;
    // Repeating blocks record last_completed_day without retiring forever
    const char* sql =
        "UPDATE tasks SET "
        "completed = CASE WHEN repeat_rule != '' THEN 0 ELSE 1 END, "
        "active = 0, "
        "status = CASE WHEN repeat_rule != '' THEN 'scheduled' ELSE 'completed' END, "
        "last_completed_day = ? "
        "WHERE id = ?;";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, day_bucket);
    bind_text(st, 2, id);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    // Every completed day is kept, so the calendar can tick past days
    if (ok && sqlite3_prepare_v2(db_, "INSERT OR IGNORE INTO task_completions (task_id, day_bucket) VALUES (?,?);",
                                 -1, &st, nullptr) == SQLITE_OK) {
        bind_text(st, 1, id);
        bind_text(st, 2, day_bucket);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    return ok;
}

bool SqliteStore::add_task_allowed_app(const std::string& id, const std::string& app) {
    if (id.empty() || app.empty()) return false;
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;

    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT " LUCENT_RULE_COLS " FROM tasks WHERE id=?;", -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, id);
    const bool found = sqlite3_step(st) == SQLITE_ROW;
    const MatchRules before = found ? rules_from_cols(st, 0) : MatchRules{};
    sqlite3_finalize(st);
    if (!found) return false;

    MatchRules after = before;
    rule_match::add_app(after, app);
    if (after == before) return true; // already allowed
    if (sqlite3_prepare_v2(db_, "UPDATE tasks SET match_exe=?, match_package=? WHERE id=?;", -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, after.exe);
    bind_text(st, 2, after.package);
    bind_text(st, 3, id);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool SqliteStore::set_task_status(const std::string& id, const std::string& status) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "UPDATE tasks SET status=? WHERE id=?;", -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, status);
    bind_text(st, 2, id);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool SqliteStore::increment_task_snooze(const std::string& id) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "UPDATE tasks SET snooze_count = snooze_count + 1 WHERE id=?;", -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, id);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool SqliteStore::set_active_task(const std::string& id, bool tiny_mode) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    exec_sql_locked("UPDATE tasks SET active=0, active_tiny=0 WHERE active!=0 OR active_tiny!=0;");
    if (id.empty()) return true;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "UPDATE tasks SET active=1, active_tiny=?, status='active' WHERE id=?;", -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int(st, 1, tiny_mode ? 1 : 0);
    bind_text(st, 2, id);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

std::vector<HabitTrigger> SqliteStore::list_habits() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<HabitTrigger> out;
    if (!db_) return out;

    const char* sql =
        "SELECT id, task_id, title, tiny_action, launch_target, trigger_type, trigger_spec, "
        "strictness, bucket, duration_minutes, enabled, last_fired_epoch_s, "
        "pad_seed, pad_timbre, pad_min_hz, pad_max_hz, pad_step_sec, "
        "pad_notes, pad_attack, pad_release, pad_warmth_hz "
        "FROM habit_triggers ORDER BY id ASC;";

    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return out;
    while (sqlite3_step(st) == SQLITE_ROW) {
        HabitTrigger h{};
        h.id = col_text(st, 0);
        h.task_id = col_text(st, 1);
        h.title = col_text(st, 2);
        h.tiny_action = col_text(st, 3);
        h.launch_target = col_text(st, 4);
        h.trigger_type = static_cast<TriggerType>(sqlite3_column_int(st, 5));
        h.trigger_spec = col_text(st, 6);
        h.strictness = static_cast<Strictness>(sqlite3_column_int(st, 7));
        h.bucket = static_cast<LifeBucket>(sqlite3_column_int(st, 8));
        h.duration_minutes = sqlite3_column_int(st, 9);
        h.enabled = sqlite3_column_int(st, 10) != 0;
        h.last_fired_epoch_s = sqlite3_column_int64(st, 11);
        h.pad = pad_from_cols(st, 12);
        out.push_back(std::move(h));
    }
    sqlite3_finalize(st);
    return out;
}

bool SqliteStore::upsert_habit(const HabitTrigger& habit) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    const PadConfig p = PadSynth::sanitized(habit.pad);
    const std::string id = habit.id.empty() ? generate_id("h") : habit.id;

    const char* sql =
        "INSERT INTO habit_triggers ("
        "id, task_id, title, tiny_action, launch_target, trigger_type, trigger_spec, "
        "strictness, bucket, duration_minutes, enabled, last_fired_epoch_s, "
        "pad_seed, pad_timbre, pad_min_hz, pad_max_hz, pad_step_sec, "
        "pad_notes, pad_attack, pad_release, pad_warmth_hz"
        ") VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?) "
        "ON CONFLICT(id) DO UPDATE SET "
        "task_id=excluded.task_id, title=excluded.title, tiny_action=excluded.tiny_action, "
        "launch_target=excluded.launch_target, trigger_type=excluded.trigger_type, "
        "trigger_spec=excluded.trigger_spec, strictness=excluded.strictness, bucket=excluded.bucket, "
        "duration_minutes=excluded.duration_minutes, enabled=excluded.enabled, "
        "last_fired_epoch_s=excluded.last_fired_epoch_s, pad_seed=excluded.pad_seed, "
        "pad_timbre=excluded.pad_timbre, pad_min_hz=excluded.pad_min_hz, pad_max_hz=excluded.pad_max_hz, "
        "pad_step_sec=excluded.pad_step_sec, pad_notes=excluded.pad_notes, pad_attack=excluded.pad_attack, "
        "pad_release=excluded.pad_release, pad_warmth_hz=excluded.pad_warmth_hz;";

    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, id);
    bind_text(st, 2, habit.task_id);
    bind_text(st, 3, habit.title);
    bind_text(st, 4, habit.tiny_action);
    bind_text(st, 5, habit.launch_target);
    sqlite3_bind_int(st, 6, static_cast<int>(habit.trigger_type));
    bind_text(st, 7, habit.trigger_spec);
    sqlite3_bind_int(st, 8, static_cast<int>(habit.strictness));
    sqlite3_bind_int(st, 9, static_cast<int>(habit.bucket));
    sqlite3_bind_int(st, 10, std::max(1, habit.duration_minutes));
    sqlite3_bind_int(st, 11, habit.enabled ? 1 : 0);
    sqlite3_bind_int64(st, 12, habit.last_fired_epoch_s);
    bind_text(st, 13, p.seed);
    sqlite3_bind_int(st, 14, static_cast<int>(p.timbre));
    sqlite3_bind_double(st, 15, p.min_hz);
    sqlite3_bind_double(st, 16, p.max_hz);
    sqlite3_bind_double(st, 17, p.step_sec);
    sqlite3_bind_int(st, 18, p.note_count);
    sqlite3_bind_double(st, 19, p.attack_sec);
    sqlite3_bind_double(st, 20, p.release_sec);
    sqlite3_bind_double(st, 21, p.warmth_hz);

    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool SqliteStore::delete_habit(const std::string& id) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM habit_triggers WHERE id=?;", -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, id);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool SqliteStore::mark_habit_fired(const std::string& id, int64_t epoch_s) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "UPDATE habit_triggers SET last_fired_epoch_s=? WHERE id=?;", -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, epoch_s);
    bind_text(st, 2, id);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

std::vector<ShelfItem> SqliteStore::list_shelf_items(std::optional<ShelfKind> kind_filter) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<ShelfItem> out;
    if (!db_) return out;

    const char* sql = kind_filter.has_value()
        ? "SELECT id, shelf_kind, title, est_minutes, energy_level, progress_cursor, launch_target, tiny_action, completed "
          "FROM shelf_items WHERE shelf_kind=? ORDER BY completed ASC, id ASC;"
        : "SELECT id, shelf_kind, title, est_minutes, energy_level, progress_cursor, launch_target, tiny_action, completed "
          "FROM shelf_items ORDER BY shelf_kind ASC, completed ASC, id ASC;";

    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return out;
    if (kind_filter.has_value()) {
        sqlite3_bind_int(st, 1, static_cast<int>(*kind_filter));
    }
    while (sqlite3_step(st) == SQLITE_ROW) {
        ShelfItem s{};
        s.id = col_text(st, 0);
        s.kind = static_cast<ShelfKind>(sqlite3_column_int(st, 1));
        s.title = col_text(st, 2);
        s.est_minutes = sqlite3_column_int(st, 3);
        s.energy_level = col_text(st, 4);
        s.progress_cursor = col_text(st, 5);
        s.launch_target = col_text(st, 6);
        s.tiny_action = col_text(st, 7);
        s.completed = sqlite3_column_int(st, 8) != 0;
        out.push_back(std::move(s));
    }
    sqlite3_finalize(st);
    return out;
}

bool SqliteStore::upsert_shelf_item(const ShelfItem& item) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    const std::string id = item.id.empty() ? generate_id("s") : item.id;

    const char* sql =
        "INSERT INTO shelf_items ("
        "id, shelf_kind, title, est_minutes, energy_level, progress_cursor, launch_target, tiny_action, completed"
        ") VALUES (?,?,?,?,?,?,?,?,?) "
        "ON CONFLICT(id) DO UPDATE SET "
        "shelf_kind=excluded.shelf_kind, title=excluded.title, est_minutes=excluded.est_minutes, "
        "energy_level=excluded.energy_level, progress_cursor=excluded.progress_cursor, "
        "launch_target=excluded.launch_target, tiny_action=excluded.tiny_action, completed=excluded.completed;";

    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, id);
    sqlite3_bind_int(st, 2, static_cast<int>(item.kind));
    bind_text(st, 3, item.title);
    sqlite3_bind_int(st, 4, std::max(5, item.est_minutes));
    bind_text(st, 5, item.energy_level.empty() ? "Med" : item.energy_level);
    bind_text(st, 6, item.progress_cursor);
    bind_text(st, 7, item.launch_target);
    bind_text(st, 8, item.tiny_action);
    sqlite3_bind_int(st, 9, item.completed ? 1 : 0);

    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool SqliteStore::delete_shelf_item(const std::string& id) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM shelf_items WHERE id=?;", -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, id);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

std::string SqliteStore::advance_shelf_progress(const std::string& id) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return {};
    std::string cur;
    {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT progress_cursor FROM shelf_items WHERE id=?;", -1, &st, nullptr) != SQLITE_OK) return {};
        bind_text(st, 1, id);
        if (sqlite3_step(st) == SQLITE_ROW) cur = col_text(st, 0);
        sqlite3_finalize(st);
    }

    // Increment trailing integer in strings like "Ep 12" -> "Ep 13", "Pt.4" -> "Pt.5", "Run 14" -> "Run 15"
    std::string next = cur;
    if (cur.empty()) {
        next = "Ep 2";
    } else {
        size_t end = cur.size();
        while (end > 0 && !std::isdigit(static_cast<unsigned char>(cur[end - 1]))) --end;
        size_t start = end;
        while (start > 0 && std::isdigit(static_cast<unsigned char>(cur[start - 1]))) --start;
        if (start < end) {
            const int val = std::stoi(cur.substr(start, end - start));
            next = cur.substr(0, start) + std::to_string(val + 1) + cur.substr(end);
        } else {
            next = cur + " +1";
        }
    }

    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "UPDATE shelf_items SET progress_cursor=? WHERE id=?;", -1, &st, nullptr) == SQLITE_OK) {
        bind_text(st, 1, next);
        bind_text(st, 2, id);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    return next;
}

std::vector<ServiceGroup> SqliteStore::list_service_groups() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<ServiceGroup> out;
    if (!db_) return out;

    const char* sql =
        "SELECT id, name, daily_limit_sec, sitting_limit_sec, cooldown_sec, reset_hour_local, exempt_when_on_task, "
        "checkin_every_sec, " LUCENT_RULE_COLS " FROM service_groups ORDER BY id ASC;";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return out;
    while (sqlite3_step(st) == SQLITE_ROW) {
        ServiceGroup g{};
        g.id = col_text(st, 0);
        g.name = col_text(st, 1);
        g.daily_limit_sec = sqlite3_column_int(st, 2);
        g.sitting_limit_sec = sqlite3_column_int(st, 3);
        g.cooldown_sec = sqlite3_column_int(st, 4);
        g.reset_hour_local = sqlite3_column_int(st, 5);
        g.exempt_when_on_task = sqlite3_column_int(st, 6) != 0;
        g.checkin_every_sec = std::max(0, sqlite3_column_int(st, 7));
        g.rules = rules_from_cols(st, 8);
        out.push_back(std::move(g));
    }
    sqlite3_finalize(st);
    return out;
}

bool SqliteStore::upsert_service_group(const ServiceGroup& grp) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    const char* sql =
        "INSERT INTO service_groups (id, name, daily_limit_sec, sitting_limit_sec, cooldown_sec, reset_hour_local, "
        "exempt_when_on_task, checkin_every_sec, " LUCENT_RULE_COLS ") "
        "VALUES (?,?,?,?,?,?,?,?," LUCENT_RULE_PARAMS ") "
        "ON CONFLICT(id) DO UPDATE SET name=excluded.name, "
        "daily_limit_sec=excluded.daily_limit_sec, sitting_limit_sec=excluded.sitting_limit_sec, "
        "cooldown_sec=excluded.cooldown_sec, reset_hour_local=excluded.reset_hour_local, "
        "exempt_when_on_task=excluded.exempt_when_on_task, checkin_every_sec=excluded.checkin_every_sec, "
        LUCENT_RULE_UPSERT ";";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, grp.id);
    bind_text(st, 2, grp.name);
    sqlite3_bind_int(st, 3, grp.daily_limit_sec);
    sqlite3_bind_int(st, 4, grp.sitting_limit_sec);
    sqlite3_bind_int(st, 5, grp.cooldown_sec);
    sqlite3_bind_int(st, 6, grp.reset_hour_local);
    sqlite3_bind_int(st, 7, grp.exempt_when_on_task ? 1 : 0);
    sqlite3_bind_int(st, 8, std::max(0, grp.checkin_every_sec));
    bind_rules(st, 9, grp.rules);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool SqliteStore::delete_service_group(const std::string& id) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_ || id.empty()) return false;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM usage_spans WHERE service_id=?;", -1, &st, nullptr) == SQLITE_OK) {
        bind_text(st, 1, id);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    if (sqlite3_prepare_v2(db_, "DELETE FROM service_groups WHERE id=?;", -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, id);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool SqliteStore::add_usage_span_locked(const UsageSpan& span) {
    if (!db_ || span.end_epoch_s <= span.start_epoch_s) return false;
    const std::string sid = span.span_id.empty() ? generate_id("sp") : span.span_id;
    const char* sql =
        "INSERT OR REPLACE INTO usage_spans "
        "(span_id, service_id, device_id, day_bucket, start_epoch_s, end_epoch_s, contextual_exempt, "
        "match_kind, match_text, match_app) "
        "VALUES (?,?,?,?,?,?,?,?,?,?);";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, sid);
    bind_text(st, 2, span.service_id);
    bind_text(st, 3, span.device_id);
    bind_text(st, 4, span.day_bucket);
    sqlite3_bind_int64(st, 5, span.start_epoch_s);
    sqlite3_bind_int64(st, 6, span.end_epoch_s);
    sqlite3_bind_int(st, 7, span.contextual_exempt ? 1 : 0);
    bind_text(st, 8, span.match_kind);
    bind_text(st, 9, span.match_text);
    bind_text(st, 10, span.match_app);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool SqliteStore::add_usage_span(const UsageSpan& span) {
    std::lock_guard<std::mutex> lock(mu_);
    return add_usage_span_locked(span);
}

std::vector<UsageSpan> SqliteStore::list_usage_spans(const std::vector<std::string>& day_buckets) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<UsageSpan> out;
    if (!db_) return out;

    std::ostringstream sql;
    sql << "SELECT span_id, service_id, device_id, day_bucket, start_epoch_s, end_epoch_s, contextual_exempt, "
        << "match_kind, match_text, match_app FROM usage_spans";
    if (!day_buckets.empty()) {
        sql << " WHERE day_bucket IN (";
        for (size_t i = 0; i < day_buckets.size(); ++i) {
            if (i) sql << ',';
            sql << '?';
        }
        sql << ")";
    }
    sql << " ORDER BY start_epoch_s ASC;";

    sqlite3_stmt* st = nullptr;
    const std::string sql_str = sql.str();
    if (sqlite3_prepare_v2(db_, sql_str.c_str(), -1, &st, nullptr) != SQLITE_OK) return out;
    for (size_t i = 0; i < day_buckets.size(); ++i) {
        bind_text(st, static_cast<int>(i + 1), day_buckets[i]);
    }
    while (sqlite3_step(st) == SQLITE_ROW) {
        UsageSpan sp{};
        sp.span_id = col_text(st, 0);
        sp.service_id = col_text(st, 1);
        sp.device_id = col_text(st, 2);
        sp.day_bucket = col_text(st, 3);
        sp.start_epoch_s = sqlite3_column_int64(st, 4);
        sp.end_epoch_s = sqlite3_column_int64(st, 5);
        sp.contextual_exempt = sqlite3_column_int(st, 6) != 0;
        sp.match_kind = col_text(st, 7);
        sp.match_text = col_text(st, 8);
        sp.match_app = col_text(st, 9);
        out.push_back(std::move(sp));
    }
    sqlite3_finalize(st);
    return out;
}

bool SqliteStore::clear_usage_spans_for_day(const std::string& day_bucket) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM usage_spans WHERE day_bucket=?;", -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, day_bucket);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

int64_t SqliteStore::compute_used_seconds(const std::string& service_id, const std::string& day_bucket) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return 0;

    std::vector<std::pair<int64_t, int64_t>> intervals;
    const char* sql =
        "SELECT start_epoch_s, end_epoch_s FROM usage_spans "
        "WHERE service_id=? AND day_bucket=? AND contextual_exempt=0 "
        "ORDER BY start_epoch_s ASC;";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return 0;
    bind_text(st, 1, service_id);
    bind_text(st, 2, day_bucket);
    while (sqlite3_step(st) == SQLITE_ROW) {
        const int64_t a = sqlite3_column_int64(st, 0);
        const int64_t b = sqlite3_column_int64(st, 1);
        if (b > a) intervals.emplace_back(a, b);
    }
    sqlite3_finalize(st);

    if (intervals.empty()) return 0;
    // CRDT interval-union: overlapping PC + Android spans count once, never 2x!
    int64_t total = 0;
    int64_t cur_s = intervals[0].first;
    int64_t cur_e = intervals[0].second;
    for (size_t i = 1; i < intervals.size(); ++i) {
        if (intervals[i].first <= cur_e) {
            cur_e = std::max(cur_e, intervals[i].second);
        } else {
            total += (cur_e - cur_s);
            cur_s = intervals[i].first;
            cur_e = intervals[i].second;
        }
    }
    total += (cur_e - cur_s);
    return total;
}

std::vector<GuardEntry> SqliteStore::list_decision_cache(size_t limit) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<GuardEntry> out;
    if (!db_) return out;

    const char* sql =
        "SELECT context_cluster, target, verdict, confidence, source, category, pinned "
        "FROM decision_cache LIMIT ?;";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return out;
    sqlite3_bind_int(st, 1, static_cast<int>(limit));
    while (sqlite3_step(st) == SQLITE_ROW) {
        GuardEntry g{};
        g.context_cluster = col_text(st, 0);
        g.target = col_text(st, 1);
        g.verdict = static_cast<GuardVerdict>(sqlite3_column_int(st, 2));
        g.confidence = static_cast<float>(sqlite3_column_double(st, 3));
        g.source = col_text(st, 4);
        g.category = col_text(st, 5);
        g.pinned = sqlite3_column_int(st, 6) != 0;
        out.push_back(std::move(g));
    }
    sqlite3_finalize(st);
    return out;
}

bool SqliteStore::upsert_decision_cache(const GuardEntry& entry) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    const std::string key = entry.context_cluster + "::" + entry.target;
    const char* sql =
        "INSERT OR REPLACE INTO decision_cache "
        "(cache_key, context_cluster, target, verdict, confidence, source, category, pinned) "
        "VALUES (?,?,?,?,?,?,?,?);";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, key);
    bind_text(st, 2, entry.context_cluster);
    bind_text(st, 3, entry.target);
    sqlite3_bind_int(st, 4, static_cast<int>(entry.verdict));
    sqlite3_bind_double(st, 5, entry.confidence);
    bind_text(st, 6, entry.source);
    bind_text(st, 7, entry.category);
    sqlite3_bind_int(st, 8, entry.pinned ? 1 : 0);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool SqliteStore::delete_decision_cache_entry(const std::string& context_cluster, const std::string& target) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    const std::string key = context_cluster + "::" + target;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM decision_cache WHERE cache_key=?;", -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, key);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool SqliteStore::clear_decision_cache() {
    std::lock_guard<std::mutex> lock(mu_);
    return exec_sql_locked("DELETE FROM decision_cache;");
}

bool SqliteStore::upsert_activity_event_locked(ActivityEvent& ev) {
    if (!db_ || ev.end_epoch_s <= ev.start_epoch_s) return false;
    if (ev.id > 0) {
        const char* sql =
            "UPDATE activity_events SET end_epoch_s=?, window_title=?, domain=?, url=?, category=?, bucket=?, is_afk=? "
            "WHERE id=?;";
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
        sqlite3_bind_int64(st, 1, ev.end_epoch_s);
        bind_text(st, 2, ev.window_title);
        bind_text(st, 3, ev.domain);
        bind_text(st, 4, ev.url);
        bind_text(st, 5, ev.category);
        sqlite3_bind_int(st, 6, static_cast<int>(ev.bucket));
        sqlite3_bind_int(st, 7, ev.is_afk ? 1 : 0);
        sqlite3_bind_int64(st, 8, ev.id);
        const bool ok = sqlite3_step(st) == SQLITE_DONE;
        sqlite3_finalize(st);
        return ok;
    }

    const char* sql =
        "INSERT INTO activity_events "
        "(day_bucket, start_epoch_s, end_epoch_s, app_exe, window_title, domain, url, category, bucket, is_afk) "
        "VALUES (?,?,?,?,?,?,?,?,?,?);";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, ev.day_bucket);
    sqlite3_bind_int64(st, 2, ev.start_epoch_s);
    sqlite3_bind_int64(st, 3, ev.end_epoch_s);
    bind_text(st, 4, ev.app_exe);
    bind_text(st, 5, ev.window_title);
    bind_text(st, 6, ev.domain);
    bind_text(st, 7, ev.url);
    bind_text(st, 8, ev.category);
    sqlite3_bind_int(st, 9, static_cast<int>(ev.bucket));
    sqlite3_bind_int(st, 10, ev.is_afk ? 1 : 0);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    if (ok) {
        ev.id = sqlite3_last_insert_rowid(db_);
    }
    sqlite3_finalize(st);
    return ok;
}

bool SqliteStore::upsert_activity_event(ActivityEvent& ev) {
    std::lock_guard<std::mutex> lock(mu_);
    return upsert_activity_event_locked(ev);
}

int SqliteStore::insert_activity_events_bulk(const std::vector<ActivityEvent>& events) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_ || events.empty()) return 0;
    if (!exec_sql_locked("BEGIN IMMEDIATE;")) return 0;

    const char* sql =
        "INSERT INTO activity_events "
        "(day_bucket, start_epoch_s, end_epoch_s, app_exe, window_title, domain, url, category, bucket, is_afk) "
        "VALUES (?,?,?,?,?,?,?,?,?,?);";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
        exec_sql_locked("ROLLBACK;");
        return 0;
    }

    int inserted = 0;
    for (const auto& ev : events) {
        if (ev.end_epoch_s <= ev.start_epoch_s) continue;
        sqlite3_reset(st);
        sqlite3_clear_bindings(st);
        bind_text(st, 1, ev.day_bucket);
        sqlite3_bind_int64(st, 2, ev.start_epoch_s);
        sqlite3_bind_int64(st, 3, ev.end_epoch_s);
        bind_text(st, 4, ev.app_exe);
        bind_text(st, 5, ev.window_title);
        bind_text(st, 6, ev.domain);
        bind_text(st, 7, ev.url);
        bind_text(st, 8, ev.category);
        sqlite3_bind_int(st, 9, static_cast<int>(ev.bucket));
        sqlite3_bind_int(st, 10, ev.is_afk ? 1 : 0);
        if (sqlite3_step(st) == SQLITE_DONE) {
            ++inserted;
        }
    }
    sqlite3_finalize(st);
    if (!exec_sql_locked("COMMIT;")) {
        exec_sql_locked("ROLLBACK;");
        return 0;
    }
    return inserted;
}

std::vector<ActivityEvent> SqliteStore::list_activity_events(const std::vector<std::string>& day_buckets,
                                                             const std::string& filter_query) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<ActivityEvent> out;
    if (!db_) return out;

    std::ostringstream sql;
    sql << "SELECT id, day_bucket, start_epoch_s, end_epoch_s, app_exe, window_title, domain, url, category, bucket, is_afk "
        << "FROM activity_events WHERE 1=1";
    if (!day_buckets.empty()) {
        sql << " AND day_bucket IN (";
        for (size_t i = 0; i < day_buckets.size(); ++i) {
            if (i) sql << ',';
            sql << '?';
        }
        sql << ")";
    }
    const bool has_filter = !filter_query.empty();
    if (has_filter) {
        sql << " AND (LOWER(app_exe) LIKE ? OR LOWER(window_title) LIKE ? OR LOWER(domain) LIKE ? OR LOWER(category) LIKE ?)";
    }
    sql << " ORDER BY start_epoch_s ASC;";

    sqlite3_stmt* st = nullptr;
    const std::string sql_str = sql.str();
    if (sqlite3_prepare_v2(db_, sql_str.c_str(), -1, &st, nullptr) != SQLITE_OK) return out;
    int idx = 1;
    for (const auto& b : day_buckets) {
        bind_text(st, idx++, b);
    }
    if (has_filter) {
        std::string pat = "%";
        for (char c : filter_query) pat.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        pat.push_back('%');
        bind_text(st, idx++, pat);
        bind_text(st, idx++, pat);
        bind_text(st, idx++, pat);
        bind_text(st, idx++, pat);
    }

    while (sqlite3_step(st) == SQLITE_ROW) {
        ActivityEvent ev{};
        ev.id = sqlite3_column_int64(st, 0);
        ev.day_bucket = col_text(st, 1);
        ev.start_epoch_s = sqlite3_column_int64(st, 2);
        ev.end_epoch_s = sqlite3_column_int64(st, 3);
        ev.app_exe = col_text(st, 4);
        ev.window_title = col_text(st, 5);
        ev.domain = col_text(st, 6);
        ev.url = col_text(st, 7);
        ev.category = col_text(st, 8);
        ev.bucket = static_cast<LifeBucket>(sqlite3_column_int(st, 9));
        ev.is_afk = sqlite3_column_int(st, 10) != 0;
        out.push_back(std::move(ev));
    }
    sqlite3_finalize(st);
    return out;
}

std::vector<CategoryRule> SqliteStore::list_category_rules() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<CategoryRule> out;
    if (!db_) return out;
    const char* sql = "SELECT id, category, bucket, priority, " LUCENT_RULE_COLS " FROM category_rules ORDER BY priority ASC, id ASC;";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return out;
    while (sqlite3_step(st) == SQLITE_ROW) {
        CategoryRule r{};
        r.id = col_text(st, 0);
        r.category = col_text(st, 1);
        r.bucket = static_cast<LifeBucket>(sqlite3_column_int(st, 2));
        r.priority = sqlite3_column_int(st, 3);
        r.rules = rules_from_cols(st, 4);
        out.push_back(std::move(r));
    }
    sqlite3_finalize(st);
    return out;
}

bool SqliteStore::upsert_category_rule(const CategoryRule& rule) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_ || !rule_match::has_rules(rule.rules)) return false;
    const std::string id = rule.id.empty() ? generate_id("cr") : rule.id;
    const char* sql =
        "INSERT INTO category_rules (id, category, bucket, priority, " LUCENT_RULE_COLS ") VALUES (?,?,?,?," LUCENT_RULE_PARAMS ") "
        "ON CONFLICT(id) DO UPDATE SET category=excluded.category, bucket=excluded.bucket, priority=excluded.priority, "
        LUCENT_RULE_UPSERT ";";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, id);
    bind_text(st, 2, rule.category.empty() ? "Work" : rule.category);
    sqlite3_bind_int(st, 3, static_cast<int>(rule.bucket));
    sqlite3_bind_int(st, 4, rule.priority);
    bind_rules(st, 5, rule.rules);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool SqliteStore::delete_category_rule(const std::string& id) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_ || id.empty()) return false;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM category_rules WHERE id=?;", -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, id);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

int SqliteStore::reclassify_activity_events(const std::vector<CategoryRule>& user_rules) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return 0;

    struct RowKey {
        int64_t id;
        std::string app_exe;
        std::string window_title;
        std::string domain;
        std::string url;
        std::string old_cat;
        int old_bucket;
    };
    std::vector<RowKey> rows;
    {
        sqlite3_stmt* st = nullptr;
        const char* sel = "SELECT id, app_exe, window_title, domain, url, category, bucket FROM activity_events WHERE is_afk=0;";
        if (sqlite3_prepare_v2(db_, sel, -1, &st, nullptr) != SQLITE_OK) return 0;
        while (sqlite3_step(st) == SQLITE_ROW) {
            rows.push_back(RowKey{
                sqlite3_column_int64(st, 0),
                col_text(st, 1),
                col_text(st, 2),
                col_text(st, 3),
                col_text(st, 4),
                col_text(st, 5),
                sqlite3_column_int(st, 6)
            });
        }
        sqlite3_finalize(st);
    }
    if (rows.empty()) return 0;

    if (!exec_sql_locked("BEGIN IMMEDIATE;")) return 0;
    sqlite3_stmt* upd = nullptr;
    if (sqlite3_prepare_v2(db_, "UPDATE activity_events SET category=?, bucket=? WHERE id=?;", -1, &upd, nullptr) != SQLITE_OK) {
        exec_sql_locked("ROLLBACK;");
        return 0;
    }

    // History repeats the same windows many times: each distinct one is matched once
    std::unordered_map<std::string, ClassifiedActivity> seen;
    int updated = 0;
    for (const auto& r : rows) {
        auto [it, fresh] = seen.try_emplace(r.app_exe + '\x1F' + r.window_title + '\x1F' + r.domain + '\x1F' + r.url);
        if (fresh) it->second = ActivityTracker::classify(r.app_exe, r.window_title, r.domain, r.url, false, user_rules);
        const ClassifiedActivity& cls = it->second;
        if (cls.category != r.old_cat || static_cast<int>(cls.bucket) != r.old_bucket) {
            sqlite3_reset(upd);
            sqlite3_clear_bindings(upd);
            bind_text(upd, 1, cls.category);
            sqlite3_bind_int(upd, 2, static_cast<int>(cls.bucket));
            sqlite3_bind_int64(upd, 3, r.id);
            if (sqlite3_step(upd) == SQLITE_DONE) ++updated;
        }
    }
    sqlite3_finalize(upd);
    if (!exec_sql_locked("COMMIT;")) {
        exec_sql_locked("ROLLBACK;");
        return 0;
    }
    return updated;
}

bool SqliteStore::add_session_log(const SessionLog& log) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_ || log.duration_sec <= 0) return false;
    const char* sql =
        "INSERT INTO session_logs (day_bucket, started_epoch_s, ended_epoch_s, duration_sec, title, bucket, strictness, tiny_mode, completed, source_kind, extended_from_tiny) "
        "VALUES (?,?,?,?,?,?,?,?,?,?,?);";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, log.day_bucket);
    sqlite3_bind_int64(st, 2, log.started_epoch_s);
    sqlite3_bind_int64(st, 3, log.ended_epoch_s);
    sqlite3_bind_int64(st, 4, log.duration_sec);
    bind_text(st, 5, log.title);
    sqlite3_bind_int(st, 6, static_cast<int>(log.bucket));
    sqlite3_bind_int(st, 7, static_cast<int>(log.strictness));
    sqlite3_bind_int(st, 8, log.tiny_mode ? 1 : 0);
    sqlite3_bind_int(st, 9, log.completed ? 1 : 0);
    bind_text(st, 10, log.source_kind.empty() ? "block" : log.source_kind);
    sqlite3_bind_int(st, 11, log.extended_from_tiny ? 1 : 0);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

std::vector<SessionLog> SqliteStore::list_session_logs(const std::vector<std::string>& day_buckets) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<SessionLog> out;
    if (!db_) return out;

    std::ostringstream sql;
    sql << "SELECT id, day_bucket, started_epoch_s, ended_epoch_s, duration_sec, title, bucket, strictness, tiny_mode, completed, source_kind, extended_from_tiny "
        << "FROM session_logs";
    if (!day_buckets.empty()) {
        sql << " WHERE day_bucket IN (";
        for (size_t i = 0; i < day_buckets.size(); ++i) {
            if (i) sql << ',';
            sql << '?';
        }
        sql << ")";
    }
    sql << " ORDER BY ended_epoch_s DESC;";

    sqlite3_stmt* st = nullptr;
    const std::string sql_str = sql.str();
    if (sqlite3_prepare_v2(db_, sql_str.c_str(), -1, &st, nullptr) != SQLITE_OK) return out;
    for (size_t i = 0; i < day_buckets.size(); ++i) {
        bind_text(st, static_cast<int>(i + 1), day_buckets[i]);
    }
    while (sqlite3_step(st) == SQLITE_ROW) {
        SessionLog l{};
        l.id = sqlite3_column_int64(st, 0);
        l.day_bucket = col_text(st, 1);
        l.started_epoch_s = sqlite3_column_int64(st, 2);
        l.ended_epoch_s = sqlite3_column_int64(st, 3);
        l.duration_sec = sqlite3_column_int64(st, 4);
        l.title = col_text(st, 5);
        l.bucket = static_cast<LifeBucket>(sqlite3_column_int(st, 6));
        l.strictness = static_cast<Strictness>(sqlite3_column_int(st, 7));
        l.tiny_mode = sqlite3_column_int(st, 8) != 0;
        l.completed = sqlite3_column_int(st, 9) != 0;
        l.source_kind = col_text(st, 10);
        if (l.source_kind.empty()) l.source_kind = "block";
        l.extended_from_tiny = sqlite3_column_int(st, 11) != 0;
        out.push_back(std::move(l));
    }
    sqlite3_finalize(st);
    return out;
}

std::vector<SessionLog> SqliteStore::list_recent_session_logs(size_t limit) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<SessionLog> out;
    if (!db_) return out;
    const char* sql =
        "SELECT id, day_bucket, started_epoch_s, ended_epoch_s, duration_sec, title, bucket, strictness, tiny_mode, completed, source_kind, extended_from_tiny "
        "FROM session_logs ORDER BY ended_epoch_s DESC LIMIT ?;";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return out;
    sqlite3_bind_int(st, 1, static_cast<int>(limit));
    while (sqlite3_step(st) == SQLITE_ROW) {
        SessionLog l{};
        l.id = sqlite3_column_int64(st, 0);
        l.day_bucket = col_text(st, 1);
        l.started_epoch_s = sqlite3_column_int64(st, 2);
        l.ended_epoch_s = sqlite3_column_int64(st, 3);
        l.duration_sec = sqlite3_column_int64(st, 4);
        l.title = col_text(st, 5);
        l.bucket = static_cast<LifeBucket>(sqlite3_column_int(st, 6));
        l.strictness = static_cast<Strictness>(sqlite3_column_int(st, 7));
        l.tiny_mode = sqlite3_column_int(st, 8) != 0;
        l.completed = sqlite3_column_int(st, 9) != 0;
        l.source_kind = col_text(st, 10);
        if (l.source_kind.empty()) l.source_kind = "block";
        l.extended_from_tiny = sqlite3_column_int(st, 11) != 0;
        out.push_back(std::move(l));
    }
    sqlite3_finalize(st);
    return out;
}

bool SqliteStore::add_milestone_event(const MilestoneEvent& ev) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_ || ev.kind.empty()) return false;
    const char* sql =
        "INSERT INTO milestone_events (day_bucket, epoch_s, kind, title, detail) VALUES (?,?,?,?,?);";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, ev.day_bucket);
    sqlite3_bind_int64(st, 2, ev.epoch_s);
    bind_text(st, 3, ev.kind);
    bind_text(st, 4, ev.title);
    bind_text(st, 5, ev.detail);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

std::vector<MilestoneEvent> SqliteStore::list_milestone_events(const std::vector<std::string>& day_buckets) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<MilestoneEvent> out;
    if (!db_) return out;

    std::ostringstream sql;
    sql << "SELECT id, day_bucket, epoch_s, kind, title, detail FROM milestone_events";
    if (!day_buckets.empty()) {
        sql << " WHERE day_bucket IN (";
        for (size_t i = 0; i < day_buckets.size(); ++i) {
            if (i) sql << ',';
            sql << '?';
        }
        sql << ")";
    }
    sql << " ORDER BY epoch_s DESC;";

    sqlite3_stmt* st = nullptr;
    const std::string sql_str = sql.str();
    if (sqlite3_prepare_v2(db_, sql_str.c_str(), -1, &st, nullptr) != SQLITE_OK) return out;
    for (size_t i = 0; i < day_buckets.size(); ++i) {
        bind_text(st, static_cast<int>(i + 1), day_buckets[i]);
    }
    while (sqlite3_step(st) == SQLITE_ROW) {
        MilestoneEvent ev{};
        ev.id = sqlite3_column_int64(st, 0);
        ev.day_bucket = col_text(st, 1);
        ev.epoch_s = sqlite3_column_int64(st, 2);
        ev.kind = col_text(st, 3);
        ev.title = col_text(st, 4);
        ev.detail = col_text(st, 5);
        out.push_back(std::move(ev));
    }
    sqlite3_finalize(st);
    return out;
}

SqliteStore::PersistedTelemetry SqliteStore::load_telemetry(const std::string& today_bucket) const {
    std::lock_guard<std::mutex> lock(mu_);
    PersistedTelemetry out{};
    out.day_bucket = today_bucket;
    if (!db_) return out;

    const char* sql =
        "SELECT day_bucket, mouse_meters_today, mouse_meters_total, keystrokes_today, "
        "keystrokes_total, clicks_today, shipped_blocks_total, focus_seconds_today, "
        "key_heat_csv, move_grid_blob, click_grid_blob, clicks_total FROM telemetry_state WHERE id=1;";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return out;
    if (sqlite3_step(st) == SQLITE_ROW) {
        const std::string stored_day = col_text(st, 0);
        const bool same_day = (!today_bucket.empty() && stored_day == today_bucket);
        out.day_bucket = today_bucket;
        out.mouse_meters_today = same_day ? sqlite3_column_double(st, 1) : 0.0;
        out.mouse_meters_total = sqlite3_column_double(st, 2);
        out.keystrokes_today = same_day ? static_cast<uint64_t>(std::max<int64_t>(0, sqlite3_column_int64(st, 3))) : 0;
        out.keystrokes_total = static_cast<uint64_t>(std::max<int64_t>(0, sqlite3_column_int64(st, 4)));
        out.clicks_today = same_day ? static_cast<uint64_t>(std::max<int64_t>(0, sqlite3_column_int64(st, 5))) : 0;
        out.clicks_total = static_cast<uint64_t>(std::max<int64_t>(0, sqlite3_column_int64(st, 11)));
        out.shipped_blocks_total = sqlite3_column_int(st, 6);
        out.focus_seconds_today = same_day ? sqlite3_column_int(st, 7) : 0;

        const std::string kh = col_text(st, 8);
        if (!kh.empty()) {
            std::istringstream iss(kh);
            std::string tok;
            size_t idx = 0;
            while (std::getline(iss, tok, ',') && idx < out.key_heat.size()) {
                try { out.key_heat[idx] = static_cast<uint32_t>(std::stoul(tok)); } catch (...) {}
                ++idx;
            }
        }
        const int expected_bytes = static_cast<int>(sizeof(float) * PersistedTelemetry::kHeatCells);
        if (const void* b = sqlite3_column_blob(st, 9); b && sqlite3_column_bytes(st, 9) == expected_bytes) {
            std::memcpy(out.move_grid.data(), b, static_cast<size_t>(expected_bytes));
        }
        if (const void* b = sqlite3_column_blob(st, 10); b && sqlite3_column_bytes(st, 10) == expected_bytes) {
            std::memcpy(out.click_grid.data(), b, static_cast<size_t>(expected_bytes));
        }
    }
    sqlite3_finalize(st);
    return out;
}

bool SqliteStore::save_telemetry_locked(const PersistedTelemetry& t) {
    if (!db_) return false;

    std::ostringstream kh;
    for (size_t i = 0; i < t.key_heat.size(); ++i) {
        if (i) kh << ',';
        kh << t.key_heat[i];
    }

    const char* sql =
        "INSERT OR REPLACE INTO telemetry_state ("
        "id, day_bucket, mouse_meters_today, mouse_meters_total, keystrokes_today, "
        "keystrokes_total, clicks_today, shipped_blocks_total, focus_seconds_today, "
        "key_heat_csv, mouse_grid_csv, move_grid_blob, click_grid_blob, clicks_total"
        ") VALUES (1,?,?,?,?,?,?,?,?,?,'',?,?,?);";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, t.day_bucket);
    sqlite3_bind_double(st, 2, t.mouse_meters_today);
    sqlite3_bind_double(st, 3, t.mouse_meters_total);
    sqlite3_bind_int64(st, 4, static_cast<int64_t>(t.keystrokes_today));
    sqlite3_bind_int64(st, 5, static_cast<int64_t>(t.keystrokes_total));
    sqlite3_bind_int64(st, 6, static_cast<int64_t>(t.clicks_today));
    sqlite3_bind_int(st, 7, t.shipped_blocks_total);
    sqlite3_bind_int(st, 8, t.focus_seconds_today);
    bind_text(st, 9, kh.str());
    const int blob_bytes = static_cast<int>(sizeof(float) * PersistedTelemetry::kHeatCells);
    sqlite3_bind_blob(st, 10, t.move_grid.data(), blob_bytes, SQLITE_TRANSIENT);
    sqlite3_bind_blob(st, 11, t.click_grid.data(), blob_bytes, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 12, static_cast<int64_t>(t.clicks_total));
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool SqliteStore::save_telemetry(const PersistedTelemetry& t) {
    std::lock_guard<std::mutex> lock(mu_);
    return save_telemetry_locked(t);
}

bool SqliteStore::flush_periodic_batch(const PersistedTelemetry* telemetry_opt,
                                       ActivityEvent* activity_opt,
                                       const UsageSpan* span_opt) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    if (!telemetry_opt && !activity_opt && !span_opt) return true;
    if (!exec_sql_locked("BEGIN IMMEDIATE;")) return false;
    bool ok = true;
    if (telemetry_opt) ok = save_telemetry_locked(*telemetry_opt) && ok;
    if (activity_opt && activity_opt->end_epoch_s > activity_opt->start_epoch_s) {
        ok = upsert_activity_event_locked(*activity_opt) && ok;
    }
    if (span_opt && span_opt->end_epoch_s > span_opt->start_epoch_s) {
        ok = add_usage_span_locked(*span_opt) && ok;
    }
    if (ok && exec_sql_locked("COMMIT;")) return true;
    exec_sql_locked("ROLLBACK;");
    return false;
}

std::vector<EmergencyExitRecord> SqliteStore::list_emergency_exits(size_t limit) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<EmergencyExitRecord> out;
    if (!db_) return out;
    const char* sql = "SELECT id, timestamp, task_title, justification, escalated, reflection FROM emergency_exits ORDER BY id DESC LIMIT ?;";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return out;
    sqlite3_bind_int(st, 1, static_cast<int>(limit));
    while (sqlite3_step(st) == SQLITE_ROW) {
        EmergencyExitRecord r{};
        r.id = sqlite3_column_int64(st, 0);
        r.timestamp = col_text(st, 1);
        r.task_title = col_text(st, 2);
        r.justification = col_text(st, 3);
        r.escalated = sqlite3_column_int(st, 4) != 0;
        r.reflection = col_text(st, 5);
        out.push_back(std::move(r));
    }
    sqlite3_finalize(st);
    return out;
}

int64_t SqliteStore::add_emergency_exit_returning_id(const EmergencyExitRecord& rec) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return 0;
    const char* sql = "INSERT INTO emergency_exits (timestamp, task_title, justification, escalated, reflection) VALUES (?,?,?,?,?);";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return 0;
    bind_text(st, 1, rec.timestamp);
    bind_text(st, 2, rec.task_title);
    bind_text(st, 3, rec.justification);
    sqlite3_bind_int(st, 4, rec.escalated ? 1 : 0);
    bind_text(st, 5, rec.reflection);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    const int64_t row_id = ok ? sqlite3_last_insert_rowid(db_) : 0;
    sqlite3_finalize(st);
    return row_id;
}

bool SqliteStore::add_emergency_exit(const EmergencyExitRecord& rec) {
    return add_emergency_exit_returning_id(rec) > 0;
}

bool SqliteStore::update_emergency_exit_reflection(int64_t id, const std::string& reflection) {
    if (id <= 0) return false;
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    const char* sql = "UPDATE emergency_exits SET reflection=? WHERE id=?;";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    bind_text(st, 1, reflection);
    sqlite3_bind_int64(st, 2, id);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool SqliteStore::clear_all_user_data() {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    return exec_sql_locked(
        "DELETE FROM tasks; DELETE FROM task_exceptions; DELETE FROM task_completions; "
        "DELETE FROM habit_triggers; DELETE FROM shelf_items; "
        "DELETE FROM service_groups; DELETE FROM usage_spans; DELETE FROM decision_cache; "
        "DELETE FROM activity_events; DELETE FROM category_rules; DELETE FROM session_logs; "
        "DELETE FROM milestone_events; DELETE FROM emergency_exits; DELETE FROM fired_reminders; "
        "UPDATE telemetry_state SET mouse_meters_today=0, mouse_meters_total=0, keystrokes_today=0, "
        "keystrokes_total=0, clicks_today=0, clicks_total=0, shipped_blocks_total=0, focus_seconds_today=0, "
        "key_heat_csv='', mouse_grid_csv='', move_grid_blob=NULL, click_grid_blob=NULL WHERE id=1;"
    );
}

AppSettings SqliteStore::load_settings() const {
    std::lock_guard<std::mutex> lock(mu_);
    AppSettings s{};
    if (!db_) return s;

    const char* sql =
        "SELECT testing_mode, sightline_enabled, fullscreen_breakthrough, off_duty, "
        "cloudflare_sync_enabled, opt_in_verify_default, local_presence_default, "
        "daily_reset_hour, deep_work_cap_minutes, "
        "pad_seed, pad_timbre, pad_min_hz, pad_max_hz, pad_step_sec, "
        "pad_notes, pad_attack, pad_release, pad_warmth_hz, mouse_cpi, "
        "close_to_tray, win_x, win_y, win_w, win_h, win_maximized, "
        "activity_tracking_enabled, guard_enforcement_enabled, afk_threshold_sec, "
        "consistency_window_days, consistency_target_pct, daily_baseline_minutes "
        "FROM app_settings WHERE id=1;";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return s;
    if (sqlite3_step(st) == SQLITE_ROW) {
        s.testing_mode = sqlite3_column_int(st, 0) != 0;
        s.sightline_enabled = sqlite3_column_int(st, 1) != 0;
        s.fullscreen_breakthrough = sqlite3_column_int(st, 2) != 0;
        s.off_duty = sqlite3_column_int(st, 3) != 0;
        s.cloudflare_sync_enabled = sqlite3_column_int(st, 4) != 0;
        s.opt_in_verify_default = sqlite3_column_int(st, 5) != 0;
        s.local_presence_default = sqlite3_column_int(st, 6) != 0;
        s.daily_reset_hour = sqlite3_column_int(st, 7);
        s.deep_work_cap_minutes = sqlite3_column_int(st, 8);
        s.default_pad = pad_from_cols(st, 9);
        const float cpi = static_cast<float>(sqlite3_column_double(st, 18));
        if (cpi >= 100.0f && cpi <= 30000.0f) s.mouse_cpi = cpi;
        s.close_to_tray = sqlite3_column_int(st, 19) != 0;
        s.win_x = sqlite3_column_int(st, 20);
        s.win_y = sqlite3_column_int(st, 21);
        const int ww = sqlite3_column_int(st, 22);
        const int wh = sqlite3_column_int(st, 23);
        if (ww >= 720 && ww <= 8192) s.win_w = ww;
        if (wh >= 520 && wh <= 4320) s.win_h = wh;
        s.win_maximized = sqlite3_column_int(st, 24) != 0;
        s.activity_tracking_enabled = sqlite3_column_int(st, 25) != 0;
        s.guard_enforcement_enabled = sqlite3_column_int(st, 26) != 0;
        const int afk = sqlite3_column_int(st, 27);
        if (afk >= 30 && afk <= 3600) s.afk_threshold_sec = afk;
        const int cw = sqlite3_column_int(st, 28);
        if (cw >= 7 && cw <= 30) s.consistency_window_days = cw;
        const int ct = sqlite3_column_int(st, 29);
        if (ct >= 0 && ct <= 100) s.consistency_target_pct = ct;
        const int bm = sqlite3_column_int(st, 30);
        if (bm >= 5 && bm <= 120) s.daily_baseline_minutes = bm;
    }
    sqlite3_finalize(st);
    return s;
}

bool SqliteStore::save_settings(const AppSettings& s) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return false;
    const PadConfig p = PadSynth::sanitized(s.default_pad);

    const char* sql =
        "INSERT OR REPLACE INTO app_settings ("
        "id, testing_mode, sightline_enabled, fullscreen_breakthrough, off_duty, "
        "cloudflare_sync_enabled, opt_in_verify_default, local_presence_default, "
        "daily_reset_hour, deep_work_cap_minutes, "
        "pad_seed, pad_timbre, pad_min_hz, pad_max_hz, pad_step_sec, "
        "pad_notes, pad_attack, pad_release, pad_warmth_hz, mouse_cpi, "
        "close_to_tray, win_x, win_y, win_w, win_h, win_maximized, "
        "activity_tracking_enabled, guard_enforcement_enabled, afk_threshold_sec, "
        "consistency_window_days, consistency_target_pct, daily_baseline_minutes"
        ") VALUES (1,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?);";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int(st, 1, s.testing_mode ? 1 : 0);
    sqlite3_bind_int(st, 2, s.sightline_enabled ? 1 : 0);
    sqlite3_bind_int(st, 3, s.fullscreen_breakthrough ? 1 : 0);
    sqlite3_bind_int(st, 4, s.off_duty ? 1 : 0);
    sqlite3_bind_int(st, 5, s.cloudflare_sync_enabled ? 1 : 0);
    sqlite3_bind_int(st, 6, s.opt_in_verify_default ? 1 : 0);
    sqlite3_bind_int(st, 7, s.local_presence_default ? 1 : 0);
    sqlite3_bind_int(st, 8, std::clamp(s.daily_reset_hour, 0, 23));
    sqlite3_bind_int(st, 9, std::clamp(s.deep_work_cap_minutes, 30, 720));
    bind_text(st, 10, p.seed);
    sqlite3_bind_int(st, 11, static_cast<int>(p.timbre));
    sqlite3_bind_double(st, 12, p.min_hz);
    sqlite3_bind_double(st, 13, p.max_hz);
    sqlite3_bind_double(st, 14, p.step_sec);
    sqlite3_bind_int(st, 15, p.note_count);
    sqlite3_bind_double(st, 16, p.attack_sec);
    sqlite3_bind_double(st, 17, p.release_sec);
    sqlite3_bind_double(st, 18, p.warmth_hz);
    sqlite3_bind_double(st, 19, std::clamp(s.mouse_cpi, 100.0f, 30000.0f));
    sqlite3_bind_int(st, 20, s.close_to_tray ? 1 : 0);
    sqlite3_bind_int(st, 21, s.win_x);
    sqlite3_bind_int(st, 22, s.win_y);
    sqlite3_bind_int(st, 23, std::clamp(s.win_w, 720, 8192));
    sqlite3_bind_int(st, 24, std::clamp(s.win_h, 520, 4320));
    sqlite3_bind_int(st, 25, s.win_maximized ? 1 : 0);
    sqlite3_bind_int(st, 26, s.activity_tracking_enabled ? 1 : 0);
    sqlite3_bind_int(st, 27, s.guard_enforcement_enabled ? 1 : 0);
    sqlite3_bind_int(st, 28, std::clamp(s.afk_threshold_sec, 30, 3600));
    sqlite3_bind_int(st, 29, std::clamp(s.consistency_window_days, 7, 30));
    sqlite3_bind_int(st, 30, std::clamp(s.consistency_target_pct, 0, 100));
    sqlite3_bind_int(st, 31, std::clamp(s.daily_baseline_minutes, 5, 120));

    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool SqliteStore::has_reminder_fired(const std::string& key) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_ || key.empty()) return false;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT 1 FROM fired_reminders WHERE key=? LIMIT 1;", -1, &st, nullptr) != SQLITE_OK) {
        return false;
    }
    bind_text(st, 1, key);
    const bool found = (sqlite3_step(st) == SQLITE_ROW);
    sqlite3_finalize(st);
    return found;
}

bool SqliteStore::mark_reminder_fired(const std::string& key, int64_t fired_epoch_s) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_ || key.empty()) return false;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "INSERT OR REPLACE INTO fired_reminders (key, fired_epoch_s) VALUES (?,?);",
                           -1, &st, nullptr) != SQLITE_OK) {
        return false;
    }
    bind_text(st, 1, key);
    sqlite3_bind_int64(st, 2, fired_epoch_s);
    const bool ok = (sqlite3_step(st) == SQLITE_DONE);
    sqlite3_finalize(st);
    return ok;
}

bool SqliteStore::clear_fired_reminders() {
    std::lock_guard<std::mutex> lock(mu_);
    return exec_sql_locked("DELETE FROM fired_reminders;");
}

std::string SqliteStore::compute_day_bucket(int64_t epoch_s, int reset_hour_local) {
    const int64_t shifted = epoch_s - static_cast<int64_t>(reset_hour_local) * 3600;
    const std::tm tm_val = local_tm(shifted);
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d",
                  tm_val.tm_year + 1900, tm_val.tm_mon + 1, tm_val.tm_mday);
    return std::string(buf);
}

std::vector<std::string> SqliteStore::compute_recent_day_buckets(int64_t epoch_s, int days, int reset_hour_local) {
    const int n = std::clamp(days, 1, 365);
    std::vector<std::string> out;
    out.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        out.push_back(compute_day_bucket(epoch_s - static_cast<int64_t>(i) * 86400, reset_hour_local));
    }
    return out;
}

std::string SqliteStore::generate_id(const char* prefix) {
    static std::atomic<uint64_t> counter{1};
    static thread_local std::mt19937_64 rng{std::random_device{}()};
    const uint64_t r = (rng() ^ (counter.fetch_add(1) << 16)) & 0xFFFFFFULL;
    char buf[48]{};
    std::snprintf(buf, sizeof(buf), "%s_%06llx", prefix ? prefix : "id", static_cast<unsigned long long>(r));
    return std::string(buf);
}

} // namespace lucent
