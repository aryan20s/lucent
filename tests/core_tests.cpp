#include "lucent/activity.hpp"
#include "lucent/decision_cache.hpp"
#include "lucent/gemini_client.hpp"
#include "lucent/guard_engine.hpp"
#include "lucent/pad_synth.hpp"
#include "lucent/recurrence.hpp"
#include "lucent/scheduler.hpp"
#include "lucent/sqlite_store.hpp"
#include "lucent/state_store.hpp"
#include "lucent/text_util.hpp"

#include "sqlite3.h"

#include <cmath>
#include <cstdlib>
#include <ctime>
#include <iostream>

#define CHECK(cond) do { if (!(cond)) { std::cerr << "FAIL at line " << __LINE__ << ": " #cond "\n"; return 1; } } while (0)

int main() {
    using namespace lucent;

    // A service limit with its match rules (any may be empty)
    const auto make_svc = [](const char* id, const char* name, int limit_sec, const char* exe, const char* title,
                             const char* url, const char* package, bool exempt = false, int checkin_sec = 0) {
        ServiceGroup g{};
        g.id = id;
        g.name = name;
        g.daily_limit_sec = limit_sec;
        g.exempt_when_on_task = exempt;
        g.checkin_every_sec = checkin_sec;
        g.rules = MatchRules{exe, title, url, package, {}, {}, {}, {}};
        return g;
    };

    // 0. A database from before repeat rules: weekday masks become RRULEs and one-off blocks get dates.
    //    Built in a shared in-memory database, so no file is ever touched.
    {
        CHECK(sqlite3_config(SQLITE_CONFIG_URI, 1) == SQLITE_OK);
        const char* uri = "file:lucent_migrate?mode=memory&cache=shared";
        sqlite3* raw = nullptr;
        CHECK(sqlite3_open_v2(uri, &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_URI, nullptr) == SQLITE_OK);
        const int64_t mig_now = static_cast<int64_t>(std::time(nullptr));
        const int64_t mig_today = local_day_of(mig_now);
        const int64_t inst = local_epoch_at(mig_today - 3, 9 * 60 + 30);
        const std::string old_sql =
            "CREATE TABLE tasks (id TEXT PRIMARY KEY, start_time TEXT NOT NULL DEFAULT '16:30', end_time TEXT NOT NULL DEFAULT '17:30', "
            "duration_minutes INTEGER NOT NULL DEFAULT 60, title TEXT NOT NULL, definition_of_done TEXT NOT NULL DEFAULT '', "
            "context_cluster TEXT NOT NULL DEFAULT 'general', strictness INTEGER NOT NULL DEFAULT 2, bucket INTEGER NOT NULL DEFAULT 0, "
            "tiny_action TEXT NOT NULL DEFAULT '', launch_target TEXT NOT NULL DEFAULT '', opt_in_verify INTEGER NOT NULL DEFAULT 0, "
            "local_presence_check INTEGER NOT NULL DEFAULT 0, in_todays_three INTEGER NOT NULL DEFAULT 0, snooze_count INTEGER NOT NULL DEFAULT 0, "
            "completed INTEGER NOT NULL DEFAULT 0, active INTEGER NOT NULL DEFAULT 0, status TEXT NOT NULL DEFAULT 'scheduled', "
            "scheduled_epoch_s INTEGER NOT NULL DEFAULT 0, pad_seed TEXT NOT NULL DEFAULT 'PAD-4F9A', pad_timbre INTEGER NOT NULL DEFAULT 0, "
            "pad_min_hz REAL NOT NULL DEFAULT 200.0, pad_max_hz REAL NOT NULL DEFAULT 500.0, pad_step_sec REAL NOT NULL DEFAULT 0.42, "
            "pad_notes INTEGER NOT NULL DEFAULT 4, pad_attack REAL NOT NULL DEFAULT 0.22, pad_release REAL NOT NULL DEFAULT 1.9, "
            "pad_warmth_hz REAL NOT NULL DEFAULT 600.0, repeat_days_mask INTEGER NOT NULL DEFAULT 0, "
            "last_completed_day TEXT NOT NULL DEFAULT '', allowed_apps TEXT NOT NULL DEFAULT '', active_tiny INTEGER NOT NULL DEFAULT 0);"
            "INSERT INTO tasks (id, title, start_time, repeat_days_mask) VALUES ('m_wd', 'Weekdays', '09:00', 62), ('m_all', 'Daily', '07:00', 127);"
            "INSERT INTO tasks (id, title, start_time, scheduled_epoch_s) VALUES ('m_inst', 'Instant', '11:11', " + std::to_string(inst) + ");"
            "INSERT INTO tasks (id, title, start_time) VALUES ('m_late', 'Floating, passed', '00:00'), ('m_soon', 'Floating, later', '23:59');"
            "UPDATE tasks SET allowed_apps='code.exe, wikipedia.org' WHERE id='m_wd';"
            "CREATE TABLE activity_events (id INTEGER PRIMARY KEY AUTOINCREMENT, day_bucket TEXT NOT NULL, start_epoch_s INTEGER NOT NULL, "
            "end_epoch_s INTEGER NOT NULL, app_exe TEXT NOT NULL, window_title TEXT NOT NULL, domain TEXT NOT NULL DEFAULT '', "
            "url TEXT NOT NULL DEFAULT '', category TEXT NOT NULL DEFAULT 'Uncategorized', bucket INTEGER NOT NULL DEFAULT 0, is_afk INTEGER NOT NULL DEFAULT 0);"
            "INSERT INTO activity_events (day_bucket, start_epoch_s, end_epoch_s, app_exe, window_title) VALUES ('2026-12-01', 10, 20, 'Code.exe', 'main.cpp');"
            "CREATE TABLE category_rules (id TEXT PRIMARY KEY, pattern TEXT NOT NULL, match_field TEXT NOT NULL DEFAULT 'any', "
            "category TEXT NOT NULL, bucket INTEGER NOT NULL DEFAULT 0, priority INTEGER NOT NULL DEFAULT 100);"
            "INSERT INTO category_rules (id, pattern, match_field, category, bucket) VALUES ('cr_a', 'code', 'exe', 'Coding', 0), "
            "('cr_b', 'youtube.com', 'domain', 'Videos', 2);";
        CHECK(sqlite3_exec(raw, old_sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK);

        SqliteStore mig;
        CHECK(mig.open(uri, /*seed_if_empty=*/false));
        auto find = [&](const std::string& id) { return mig.get_task(id).value_or(TaskBlock{}); };
        CHECK(find("m_wd").repeat == RepeatRule::weekly(0x3E));
        CHECK(find("m_wd").start_date.empty());
        CHECK(find("m_all").repeat == RepeatRule::daily());
        CHECK(!task_is_repeating(find("m_inst")));
        CHECK(find("m_inst").start_date == day_key(mig_today - 3));
        CHECK(find("m_inst").start_time == "09:30");
        CHECK(find("m_inst").scheduled_epoch_s == 0);
        CHECK(find("m_late").start_date == day_key(mig_today + 1)); // 00:00 has passed: next is tomorrow
        if (local_epoch_at(mig_today, 23 * 60 + 59) > mig_now) CHECK(find("m_soon").start_date == day_key(mig_today));
        // The old whitelist and category patterns became match rules, exe names in their real case
        const std::string site = "^https?://([^/?#]*\\.)?";
        CHECK(find("m_wd").allowed == (MatchRules{"Code.exe", "", site + "wikipedia\\.org([/:?#]|$)", "", "", "", "", ""}));
        CHECK(find("m_all").allowed == MatchRules{});
        const auto mig_cats = mig.list_category_rules();
        CHECK(mig_cats.size() == 2 && mig_cats[0].category == "Coding" && mig_cats[0].rules.exe == "Code.exe");
        CHECK(mig_cats[1].rules.url == site + "youtube\\.com([/:?#]|$)");
        CHECK(sqlite3_exec(raw, "SELECT allowed_apps FROM tasks;", nullptr, nullptr, nullptr) != SQLITE_OK);
        CHECK(sqlite3_exec(raw, "SELECT pattern FROM category_rules;", nullptr, nullptr, nullptr) != SQLITE_OK);
        CategoryRule added{"cr_c", MatchRules{"blender.exe", "", "", "", "", "Render", "", ""}, "3D", LifeBucket::Hobby, 50};
        CHECK(mig.upsert_category_rule(added)); // the old NOT NULL columns are gone
        CHECK(!mig.upsert_category_rule(CategoryRule{})); // nothing to match
        // Reopening never migrates twice
        mig.close();
        SqliteStore again;
        CHECK(again.open(uri, false));
        CHECK(again.get_task("m_wd")->repeat == RepeatRule::weekly(0x3E));
        CHECK(again.get_task("m_wd")->allowed.exe == "Code.exe" && again.list_category_rules().size() == 3);
        again.close();
        sqlite3_close(raw);
    }

    // 1. Default warm pad config check (user requested 600 Hz warmth & 200-500 Hz pitch range)
    PadConfig cfg{};
    CHECK(std::abs(cfg.warmth_hz - 600.0f) < 0.01f);
    CHECK(std::abs(cfg.min_hz - 200.0f) < 0.01f);
    CHECK(std::abs(cfg.max_hz - 500.0f) < 0.01f);
    CHECK(cfg.note_count == 4);

    // 2. Deterministic multi-note motif within pitch range
    auto motif = PadSynth::compute_motif(cfg);
    CHECK(motif.size() == 4);
    for (size_t i = 0; i < motif.size(); ++i) {
        CHECK(motif[i].freq_hz >= cfg.min_hz && motif[i].freq_hz <= cfg.max_hz);
        if (i > 0) {
            CHECK(std::abs(motif[i].freq_hz - motif[i - 1].freq_hz) > 1.0f);
        }
    }

    // 3. Random seed changes notes & PCM synthesis produces non-silent bounded audio
    const std::string s2 = PadSynth::random_seed();
    CHECK(s2.rfind("PAD-", 0) == 0 && s2.size() == 8);
    auto pcm = PadSynth::synthesize_pcm16(cfg, 44100);
    CHECK(pcm.size() > 44100 * 2);
    int peak = 0;
    for (int16_t sample : pcm) {
        peak = std::max(peak, std::abs(static_cast<int>(sample)));
    }
    CHECK(peak > 4000 && peak <= 32767);

    // 4. Clean DecisionCache (zero fake pre-seeded entries!) + SQLite persistence
    {
        DecisionCache dc;
        CHECK(dc.size() == 0);
        CHECK(!dc.lookup("physics", "youtube.com").has_value());

        SqliteStore cdb;
        CHECK(cdb.open(":memory:", /*seed_if_empty=*/false));
        dc.put(GuardEntry{"physics", "youtube.com mit 8.01", GuardVerdict::Allow, 0.96f, "decision-1", "study_research", false}, &cdb);
        CHECK(dc.size() == 1);

        DecisionCache dc2;
        dc2.load_from_store(cdb);
        auto hit = dc2.lookup("physics", "youtube.com mit 8.01");
        CHECK(hit.has_value());
        CHECK(hit->verdict == GuardVerdict::Allow);
        CHECK(dc2.hit_rate_percent() == 100);
    }

    // 5. Embedded SQLite3 WAL Store: Tasks, Habits, Shelves, Settings & CRDT Interval-Union
    SqliteStore db;
    CHECK(db.open(":memory:", true));
    auto seeded_tasks = db.list_tasks();
    CHECK(seeded_tasks.size() >= 4);

    TaskBlock custom{};
    custom.id = "t_custom";
    custom.start_time = "22:15";
    custom.end_time = "22:45";
    custom.duration_minutes = 30;
    custom.title = "Sketch Practice";
    custom.bucket = LifeBucket::Hobby;
    custom.strictness = Strictness::L1_Gentle;
    custom.tiny_action = "Draw 1 cube (5m)";
    custom.launch_target = "https://krita.org";
    custom.pad.seed = "PAD-BEEF";
    CHECK(db.upsert_task(custom));
    auto fetched = db.get_task("t_custom");
    CHECK(fetched.has_value());
    CHECK(fetched->title == "Sketch Practice");
    CHECK(fetched->tiny_action == "Draw 1 cube (5m)");
    CHECK(fetched->launch_target == "https://krita.org");
    CHECK(db.increment_task_snooze("t_custom"));
    CHECK(db.get_task("t_custom")->snooze_count == 1);

    // Shelf Ep +1 auto-advance
    const std::string next_ep = db.advance_shelf_progress("s3");
    CHECK(next_ep == "Ep 13");

    // CRDT Interval-Union (overlapping PC + Android spans must NOT double-count!)
    const std::string day_b = "2026-12-14";
    CHECK(db.add_usage_span({"sp1", "svc_x", "win-pc", day_b, 1000, 1600, false}));   // 600s
    CHECK(db.add_usage_span({"sp2", "svc_x", "android", day_b, 1300, 1900, false}));  // overlaps 300s -> union = 900s
    CHECK(db.add_usage_span({"sp3", "svc_x", "win-pc", day_b, 2000, 2300, true}));    // contextual exempt -> ignored
    CHECK(db.compute_used_seconds("svc_x", day_b) == 900);

    // Settings round-trip (including sensible defaults & window geometry persistence)
    AppSettings set = db.load_settings();
    CHECK(set.testing_mode == false);
    CHECK(set.close_to_tray == true);
    set.off_duty = true;
    set.sightline_enabled = false;
    set.close_to_tray = false;
    set.win_x = 120;
    set.win_y = 80;
    set.win_w = 1120;
    set.win_h = 760;
    set.win_maximized = true;
    set.consistency_window_days = 30;
    set.consistency_target_pct = 85;
    set.daily_baseline_minutes = 30;
    set.default_pad.warmth_hz = 640.0f;
    CHECK(db.save_settings(set));
    AppSettings set2 = db.load_settings();
    CHECK(set2.off_duty == true);
    CHECK(set2.sightline_enabled == false);
    CHECK(set2.close_to_tray == false);
    CHECK(set2.win_x == 120 && set2.win_y == 80 && set2.win_w == 1120 && set2.win_h == 760);
    CHECK(set2.win_maximized == true);
    CHECK(set2.consistency_window_days == 30 && set2.consistency_target_pct == 85 && set2.daily_baseline_minutes == 30);
    CHECK(std::abs(set2.default_pad.warmth_hz - 640.0f) < 0.01f);

    // Service group deletion + end-time calculation + zero-initialized TelemetrySnapshot
    CHECK(db.delete_service_group("svc_x"));
    CHECK(db.compute_used_seconds("svc_x", day_b) == 0);
    CHECK(SchedulerEngine::compute_end_hhmm("19:30", 45) == "20:15");
    CHECK(SchedulerEngine::compute_end_hhmm("23:40", 30) == "00:10");
    TelemetrySnapshot empty_snap{};
    CHECK(empty_snap.mouse_meters_week == 0.0 && empty_snap.keystrokes_month == 0 && empty_snap.focus_score == 0);

    // 6. SchedulerEngine: Just 5 Min Tiny Mode, Soft Block End, Event-Anchored Triggers, Sightline & Suggestions
    SchedulerEngine sched(db);
    const int64_t now_s = static_cast<int64_t>(std::time(nullptr));
    CHECK(sched.start_task("t_custom", /*tiny_5min=*/true, now_s));
    CHECK(sched.session().active);
    CHECK(sched.session().tiny_mode);
    CHECK(sched.session().remaining_seconds == 300);

    auto tick_res = sched.fast_forward_seconds(300, now_s + 300);
    CHECK(tick_res.soft_block_ended);
    CHECK(sched.session().soft_ended);

    sched.extend_minutes(15);
    CHECK(!sched.session().soft_ended);
    CHECK(sched.session().remaining_seconds == 900);
    CHECK(sched.session().extended_from_tiny);

    // Partial session credit: stopping after >= 3 min logs completed=false instead of discarding focus time
    sched.fast_forward_seconds(240, now_s + 540);
    sched.stop_active(now_s + 540, true);
    CHECK(!sched.session().active);
    {
        auto recent_s = db.list_recent_session_logs(4);
        CHECK(!recent_s.empty());
        CHECK(!recent_s.front().completed);
        CHECK(recent_s.front().extended_from_tiny);
        CHECK(recent_s.front().duration_sec >= 540);
    }

    // Re-start task for downstream sightline check
    CHECK(sched.start_task("t_custom", /*tiny_5min=*/true, now_s + 550));

    auto anchor_evs = sched.fire_anchor_event(TriggerType::PcUnlock, now_s + 400);
    CHECK(anchor_evs.size() == 1);
    CHECK(anchor_evs[0].strictness == Strictness::L1_Gentle);
    // Cooldown prevents duplicate firing right away
    CHECK(sched.fire_anchor_event(TriggerType::PcUnlock, now_s + 410).empty());
    // Ignore cooldown in testing mode works
    CHECK(sched.fire_anchor_event(TriggerType::PcUnlock, now_s + 410, true).size() == 1);

    // Sightline cue & Off-Duty Free-Time Suggestion
    const std::string cue = sched.build_sightline_cue(now_s + 410, false);
    CHECK(cue.find("Sketch Practice") != std::string::npos);

    auto fun_sugg = sched.pick_free_time_suggestion(/*prefer_fun=*/true, 30, 0);
    CHECK(fun_sugg.has_value());
    CHECK(fun_sugg->kind != ShelfKind::Pending);

    // 7. Gemini Decision 2 request builders, response parsers, Hydrogen reflection, and local config token parser
    {
        const std::string req = GeminiClient::build_guard_decision_request(
            "Study Physics", "3 problems", "youtube.com", "MIT 8.01 Lecture");
        CHECK(req.find("\"model\":\"gemini-decision-2\"") != std::string::npos);
        CHECK(req.find("\"type\":\"noul\"") != std::string::npos);
        CHECK(req.find("\"instructions\":") != std::string::npos);
        CHECK(req.find("\"criteria\":") != std::string::npos);
        CHECK(req.find("\"options\":") == std::string::npos);

        const std::string vreq = GeminiClient::build_verification_decision_request(
            "Study Physics", "3 problems", "Solved 1-3", "iVBORw0KGgo=");
        CHECK(vreq.find("\"model\":\"gemini-decision-2\"") != std::string::npos);
        CHECK(vreq.find("\"type\":\"text\"") != std::string::npos);
        CHECK(vreq.find("\"type\":\"image\"") != std::string::npos);

        // Reject error responses cleanly
        CHECK(!GeminiClient::is_valid_decision_response("{\"error\":{\"code\":400,\"message\":\"Invalid\"}}"));

        // Parse real Decision 2 response with full [0, 1] noul range + choice + spread-aware score confidence
        const std::string ok_resp = R"({
            "answers": {
                "is_relevant": { "type": "noul", "noul": 1.0, "confidence": 0.99 },
                "activity_class": { "type": "choice", "choice": "study_research", "confidence": 0.96 },
                "distraction_risk": { "type": "score", "score": 0.15, "confidence": 0.95 }
            }
        })";
        CHECK(GeminiClient::is_valid_decision_response(ok_resp));
        const GuardEntry ge_ok = GeminiClient::parse_guard_decision_response("Study Physics", "youtube.com MIT 8.01", ok_resp);
        CHECK(ge_ok.source == "decision-2");
        CHECK(ge_ok.verdict == GuardVerdict::Allow);
        CHECK(ge_ok.category == "study_research");
        CHECK(ge_ok.confidence >= 0.98f);

        // Full 0.0 noul -> confident Block
        const std::string blk_resp = R"({
            "answers": {
                "is_relevant": { "type": "noul", "noul": 0.0, "confidence": 0.98 },
                "activity_class": { "type": "choice", "choice": "distraction", "confidence": 0.97 },
                "distraction_risk": { "type": "score", "score": 3.9, "confidence": 0.94 }
            }
        })";
        const GuardEntry ge_blk = GeminiClient::parse_guard_decision_response("Study Physics", "reddit.com", blk_resp);
        CHECK(ge_blk.verdict == GuardVerdict::Block);
        CHECK(ge_blk.category == "distraction");
        CHECK(ge_blk.confidence >= 0.97f);

        // Spread-aware rubric disagreement drops confidence below 0.70, so the result counts as uncertain
        const std::string amb_resp = R"({
            "answers": {
                "is_relevant": { "type": "noul", "noul": 0.82, "confidence": 0.82 },
                "activity_class": { "type": "choice", "choice": "neutral_tool", "confidence": 0.60 },
                "distraction_risk": { "type": "score", "score": 3.1, "confidence": 0.52 }
            }
        })";
        const GuardEntry ge_amb = GeminiClient::parse_guard_decision_response("Study Physics", "discord.exe", amb_resp);
        CHECK(ge_amb.verdict == GuardVerdict::Allow); // Tier 3 leaned Allow...
        CHECK(ge_amb.confidence < GuardEngine::kTier3UncertainThreshold);

        // ...but uncertain Tier 3 results block by default (no automatic Tier 4 escalation)
        const GuardEntry ge_amb_resolved = GuardEngine::resolve_tier3_entry(ge_amb);
        CHECK(ge_amb_resolved.verdict == GuardVerdict::Block);
        CHECK(ge_amb_resolved.category == GuardEngine::kUncertainCategory);
        CHECK(ge_amb_resolved.source == "decision-2");

        // Confident results pass through unchanged; exactly 0.70 is not uncertain
        const GuardEntry ge_ok_resolved = GuardEngine::resolve_tier3_entry(ge_ok);
        CHECK(ge_ok_resolved.verdict == GuardVerdict::Allow);
        CHECK(ge_ok_resolved.category == "study_research");
        CHECK(GuardEngine::resolve_tier3_entry(ge_blk).verdict == GuardVerdict::Block);
        CHECK(GuardEngine::resolve_tier3_entry(ge_blk).category == "distraction");
        GuardEntry ge_edge = ge_ok;
        ge_edge.confidence = 0.70f;
        CHECK(GuardEngine::resolve_tier3_entry(ge_edge).verdict == GuardVerdict::Allow);
        ge_edge.confidence = 0.69f;
        CHECK(GuardEngine::resolve_tier3_entry(ge_edge).verdict == GuardVerdict::Block);

        // Hydrogen text extraction & appeal verdict parsing
        const std::string hydro_resp = R"({"candidates":[{"content":{"parts":[{"text":"VERDICT: PASS\nClearly relevant to physics homework."}]}}]})";
        CHECK(GeminiClient::parse_hydrogen_text(hydro_resp) == "VERDICT: PASS Clearly relevant to physics homework.");
        const VerificationResult vr_pass = GeminiClient::parse_verification_response(hydro_resp, true);
        CHECK(vr_pass.passed);
        CHECK(vr_pass.model == "gemini-4-hydrogen");

        const std::string hydro_fail = R"({"candidates":[{"content":{"parts":[{"text":"VERDICT: FAIL Not related to the active block."}]}}]})";
        CHECK(!GeminiClient::parse_verification_response(hydro_fail, true).passed);

        // Grounded Tier 4 reply: text split over parts, grounding metadata after the content
        const std::string hydro_grounded = R"({"candidates":[{"content":{"parts":[{"text":"VERDICT: "},{"text":"PASS The \"docs\" page covers the API."}],"role":"model"},)"
            R"("groundingMetadata":{"webSearchQueries":["api docs"],"groundingSupports":[{"segment":{"text":"ignored"}}]}}]})";
        CHECK(GeminiClient::parse_hydrogen_text(hydro_grounded) == "VERDICT: PASS The \"docs\" page covers the API.");
        CHECK(GeminiClient::parse_verification_response(hydro_grounded, true).passed);

        // Tier 4 requests carry Google Search grounding and medium thinking
        for (const std::string& h_req : {GeminiClient::build_hydrogen_appeal_request("Essay", "Draft done", "Needed for sources", 0.5f),
                                         GeminiClient::build_hydrogen_exit_request("Essay", "Call", {})}) {
            CHECK(h_req.find(R"("tools":[{"google_search":{}}])") != std::string::npos);
            CHECK(h_req.find(R"("thinkingLevel":"medium")") != std::string::npos);
        }

        // Config file token parser (INI, quoted, BOM, JSON, empty)
        CHECK(GeminiClient::parse_api_key_from_config("# comment\ngemini_api_key = AIzaTestKey123 # inline\n") == "AIzaTestKey123");
        CHECK(GeminiClient::parse_api_key_from_config("\xEF\xBB\xBFGEMINI_API_KEY=\"AIzaQuoted456\"\r\n") == "AIzaQuoted456");
        CHECK(GeminiClient::parse_api_key_from_config("{\"gemini_api_key\": \"AIzaJson789\"}") == "AIzaJson789");
        CHECK(GeminiClient::parse_api_key_from_config("# only comments\ngemini_api_key=\n").empty());

        // Emergency exit reflection persistence round-trip
        const int64_t exit_id = db.add_emergency_exit_returning_id({"12:15", "Study Physics", "Need a quick break", true});
        CHECK(exit_id > 0);
        CHECK(db.update_emergency_exit_reflection(exit_id, "Notice the pattern and try a shorter 15-minute focus block next."));
        const auto exits_saved = db.list_emergency_exits(5);
        CHECK(!exits_saved.empty());
        CHECK(exits_saved.front().id == exit_id);
        CHECK(exits_saved.front().reflection.find("15-minute") != std::string::npos);
    }

    // 8. Missed-reminder catch-up (e.g., opened app at 15:10 when reminder was at 15:00) + Power resume
    {
        SqliteStore mdb;
        CHECK(mdb.open(":memory:", /*seed_if_empty=*/false));
        const int64_t t_1500 = SchedulerEngine::today_epoch_for_hhmm("15:00", now_s);
        const int64_t t_1510 = t_1500 + 600; // 10 minutes later
        const int64_t t_0900 = SchedulerEngine::today_epoch_for_hhmm("09:00", now_s);

        TaskBlock recent_t{};
        recent_t.id = "t_1500";
        recent_t.title = "Recent 15:00 Block";
        recent_t.start_time = "15:00";
        recent_t.scheduled_epoch_s = t_1500;
        recent_t.duration_minutes = 25;
        CHECK(mdb.upsert_task(recent_t));

        TaskBlock stale_t{};
        stale_t.id = "t_0900";
        stale_t.title = "Stale 09:00 Block";
        stale_t.start_time = "09:00";
        stale_t.scheduled_epoch_s = t_0900;
        stale_t.duration_minutes = 25;
        CHECK(mdb.upsert_task(stale_t));

        SchedulerEngine ms1(mdb);
        const auto m1 = ms1.collect_missed_reminders(t_1510, 3600);
        CHECK(m1.fire_now.size() == 1);
        CHECK(m1.fire_now[0].title == "Recent 15:00 Block");
        CHECK(m1.fire_now[0].trigger_reason.find("Missed 10 min ago") != std::string::npos);
        CHECK(m1.stale_carryover_titles.size() == 1);
        CHECK(m1.stale_carryover_titles[0] == "Stale 09:00 Block");

        // Fresh SchedulerEngine instance (simulating app restart at 15:12) must NOT double-fire!
        SchedulerEngine ms2(mdb);
        const auto m2 = ms2.collect_missed_reminders(t_1510 + 120, 3600);
        CHECK(m2.fire_now.empty());
        CHECK(m2.stale_carryover_titles.empty());

        // Power resume: short sleep pauses active session; overnight sleep closes stale session
        CHECK(ms2.start_task("t_1500", false, t_1510));
        const auto p_short = ms2.handle_power_resume(/*real_sleep_sec=*/180, t_1510 + 180);
        CHECK(p_short.paused_short_sleep);
        CHECK(ms2.session().active && !ms2.session().running);

        const auto p_overnight = ms2.handle_power_resume(/*real_sleep_sec=*/36000, t_1510 + 36000);
        CHECK(p_overnight.closed_stale_session);
        CHECK(!ms2.session().active);

        // Sightline visibility: only shown when active OR starting in <5 minutes (<300s)
        TaskBlock soon_t{};
        soon_t.id = "t_soon";
        soon_t.title = "Upcoming Physics";
        soon_t.start_time = "16:00";
        soon_t.scheduled_epoch_s = t_1510 + 600; // 10 min from t_1510
        soon_t.duration_minutes = 30;
        CHECK(mdb.upsert_task(soon_t));

        const auto st_far = ms2.compute_sightline_status(t_1510, false, 300);
        CHECK(!st_far.should_show); // 10 min away -> hidden
        const auto st_edge = ms2.compute_sightline_status(t_1510 + 300, false, 300);
        CHECK(!st_edge.should_show); // exact 5 min away (not <5m) -> hidden
        const auto st_soon = ms2.compute_sightline_status(t_1510 + 360, false, 300);
        CHECK(st_soon.should_show); // 4 min away -> visible
        CHECK(!st_soon.is_active);
        CHECK(st_soon.title == "Upcoming Physics");
        CHECK(st_soon.timing == "in 4 min");
        const auto st_off = ms2.compute_sightline_status(t_1510 + 360, true, 300);
        CHECK(!st_off.should_show); // off-duty -> hidden

        // clear_all_user_data clears service_groups & fired_reminders too
        ServiceGroup sg{};
        sg.id = "sg1";
        sg.name = "Test";
        CHECK(mdb.upsert_service_group(sg));
        CHECK(mdb.clear_all_user_data());
        CHECK(mdb.list_service_groups().empty());
        CHECK(!mdb.has_reminder_fired("task::t_1500::" + std::to_string(t_1500)));
    }

    // 8b. A block started early: its start time passes silently and a late "Start" keeps the timer
    {
        const int64_t t_1900 = SchedulerEngine::today_epoch_for_hhmm("19:00", now_s);

        TaskBlock once{};
        once.id = "t_early";
        once.title = "Early Block";
        once.start_time = "19:00";
        once.scheduled_epoch_s = t_1900;
        once.duration_minutes = 30;

        TaskBlock daily = once;
        daily.id = "t_early_rep";
        daily.title = "Early Daily Block";
        daily.scheduled_epoch_s = 0;
        daily.repeat = RepeatRule::daily();
        CHECK(task_is_repeating(daily));

        for (const TaskBlock& blk : {once, daily}) {
            SqliteStore edb;
            CHECK(edb.open(":memory:", /*seed_if_empty=*/false));
            CHECK(edb.upsert_task(blk));
            const std::string& id = blk.id;
            SchedulerEngine es(edb);
            CHECK(es.start_task(id, false, t_1900 - 600));
            es.fast_forward_seconds(600, t_1900 - 1);
            const int elapsed_before = es.session().elapsed_seconds;
            CHECK(elapsed_before == 600);

            const auto due = es.tick(1, t_1900);
            CHECK(due.fired_reminders.empty());
            CHECK(es.collect_missed_reminders(t_1900 + 300, 3600).fire_now.empty());

            // A reminder that still slipped through (e.g. an Android alarm) must not reset the block
            CHECK(es.start_task(id, false, t_1900 + 5));
            CHECK(es.session().active && es.session().task_id == id);
            CHECK(es.session().elapsed_seconds == elapsed_before + 1);
            CHECK(es.session().started_epoch_s == t_1900 - 600);
            es.stop_active(t_1900 + 10, false);
            CHECK(!es.is_session_task(id));
        }

        // Stopped before its start time: that instance is still used up. A repeating block's
        // next day stays pending; a one-off block has no further start.
        const int64_t next_day_1900 = SchedulerEngine::next_epoch_for_hhmm("19:00", t_1900);
        for (const TaskBlock& blk : {once, daily}) {
            SqliteStore sdb;
            CHECK(sdb.open(":memory:", /*seed_if_empty=*/false));
            CHECK(sdb.upsert_task(blk));
            const bool repeating = task_is_repeating(blk);
            SchedulerEngine ss(sdb);
            CHECK(ss.start_task(blk.id, false, t_1900 - 600));
            ss.stop_active(t_1900 - 300, false);
            CHECK(!ss.session().active);

            const auto next = ss.next_scheduled_reminder(t_1900 - 290);
            CHECK(next.has_value() == repeating);
            if (repeating) CHECK(next->fire_epoch_s == next_day_1900);
            CHECK(ss.tick(1, t_1900).fired_reminders.empty());
            CHECK(ss.collect_missed_reminders(t_1900 + 300, 3600).fire_now.empty());

            // A fresh engine (app restart) sees the same, since the store records it
            SchedulerEngine restarted(sdb);
            CHECK(restarted.tick(1, t_1900 + 30).fired_reminders.empty());
            CHECK(restarted.tick(1, next_day_1900).fired_reminders.size() == (repeating ? 1u : 0u));
        }

        // Started late (after today's start, which never fired): tomorrow is not used up
        {
            SqliteStore ldb;
            CHECK(ldb.open(":memory:", /*seed_if_empty=*/false));
            CHECK(ldb.upsert_task(daily));
            SchedulerEngine ls(ldb);
            CHECK(ls.start_task(daily.id, false, t_1900 + 600));
            ls.stop_active(t_1900 + 900, false);
            CHECK(ls.collect_missed_reminders(t_1900 + 1200, 3600).fire_now.empty());
            const auto next = ls.next_scheduled_reminder(t_1900 + 1200);
            CHECK(next.has_value() && next->fire_epoch_s == next_day_1900);
            CHECK(ls.tick(1, next_day_1900).fired_reminders.size() == 1);
        }

        // Without a session the same instant fires as normal
        SqliteStore idb;
        CHECK(idb.open(":memory:", /*seed_if_empty=*/false));
        CHECK(idb.upsert_task(once));
        SchedulerEngine idle(idb);
        CHECK(idle.tick(1, t_1900).fired_reminders.size() == 1);
    }

    // 9. Phase 4: ActivityTracker coalescing, privacy redaction, classification, AW JSON import & batched flush
    {
        SqliteStore adb;
        CHECK(adb.open(":memory:", /*seed_if_empty=*/false));
        ActivityTracker tracker;
        std::vector<CategoryRule> rules;

        // Contiguous samples in same window coalesce into 1 single event (0 DB writes per second!)
        const int64_t t0 = 1765800000;
        const std::string day = SqliteStore::compute_day_bucket(t0, 4);
        CHECK(!tracker.on_sample({t0, day, "Code.exe", "main.cpp - VS Code", "", "", false}, rules).has_value());
        CHECK(!tracker.on_sample({t0 + 1, day, "Code.exe", "main.cpp - VS Code", "", "", false}, rules).has_value());
        CHECK(!tracker.on_sample({t0 + 5, day, "Code.exe", "main.cpp - VS Code", "", "", false}, rules).has_value());
        CHECK(tracker.current_event() != nullptr);
        CHECK(tracker.current_event()->category == "Work");
        CHECK(tracker.current_event()->end_epoch_s == t0 + 5);

        // Switching to browser emits the finalized Code.exe event and infers domain from title
        auto fin1 = tracker.on_sample({t0 + 6, day, "chrome.exe", "Home / X - Google Chrome", "", "", false}, rules);
        CHECK(fin1.has_value());
        CHECK(fin1->app_exe == "Code.exe");
        CHECK(adb.upsert_activity_event(*fin1));
        CHECK(tracker.current_event()->domain == "x.com");
        CHECK(tracker.current_event()->category == "Mindless Drift");

        // Privacy redaction for incognito / password managers
        auto fin2 = tracker.on_sample({t0 + 20, day, "chrome.exe", "Secret Bank - Incognito", "bank.com", "https://bank.com", false}, rules);
        CHECK(fin2.has_value());
        CHECK(adb.upsert_activity_event(*fin2));
        CHECK(tracker.current_event()->window_title == "Private window");
        CHECK(tracker.current_event()->domain.empty());
        CHECK(tracker.current_event()->url.empty());

        // Single batched periodic WAL flush updates open activity + telemetry + usage span together
        SqliteStore::PersistedTelemetry pt{};
        pt.day_bucket = day;
        pt.keystrokes_today = 42;
        UsageSpan sp{"sp_batch", "svc_x", "win-pc", day, t0 + 6, t0 + 20, false};
        CHECK(adb.flush_periodic_batch(&pt, tracker.current_event_mut(), &sp));
        CHECK(tracker.current_event()->id > 0);
        CHECK(adb.compute_used_seconds("svc_x", day) == 14);

        // ActivityWatch JSON bucket import & export round-trip
        const std::string aw_json = R"JSON({
            "buckets": {
                "aw-watcher-window_pc": {
                    "events": [
                        {"timestamp": "2026-12-15T10:00:00Z", "duration": 120.0, "data": {"app": "blender.exe", "title": "donut.blend"}},
                        {"timestamp": "2026-12-15T10:02:00Z", "duration": 60.0, "data": {"app": "chrome.exe", "title": "PR #42 - GitHub", "url": "https://github.com/org/repo"}}
                    ]
                }
            }
        })JSON";
        auto imported = ActivityTracker::import_activitywatch_json(aw_json, 4, rules);
        CHECK(imported.size() == 2);
        CHECK(imported[0].category == "Hobby");
        CHECK(imported[1].domain == "github.com");
        CHECK(imported[1].category == "Work");
        CHECK(adb.insert_activity_events_bulk(imported) == 2);

        const std::string exp_csv = ActivityTracker::export_csv(imported);
        CHECK(exp_csv.find("blender.exe") != std::string::npos);
        CHECK(exp_csv.find("github.com") != std::string::npos);

        auto summary = ActivityTracker::summarize(imported);
        CHECK(summary.active_seconds == 180);
        CHECK(summary.hobby_seconds == 120);
        CHECK(summary.work_seconds == 60);
        CHECK(summary.top_domains.size() == 1 && summary.top_domains[0].label == "github.com");

        // Manual CategoryRule + historical reclassification updates past activity_events immediately
        CategoryRule custom_r{"cr_blend", MatchRules{"blender.exe", "", "", "", "", "", "", ""}, "3D Work", LifeBucket::Work, 10};
        CHECK(adb.upsert_category_rule(custom_r));
        auto rules_loaded = adb.list_category_rules();
        CHECK(rules_loaded.size() == 1);
        const int reclass_n = adb.reclassify_activity_events(rules_loaded);
        CHECK(reclass_n >= 1);
        auto reclass_evs = adb.list_activity_events({imported[0].day_bucket}, "blender");
        CHECK(!reclass_evs.empty() && reclass_evs[0].category == "3D Work" && reclass_evs[0].bucket == LifeBucket::Work);

        // Session logs + Non-punitive Rolling Consistency, 5-min breakthroughs, Hobby inclusion, Quotas & Milestones
        const int64_t p_now = 1765800000;
        const std::string d0 = SqliteStore::compute_day_bucket(p_now, 4);
        const std::string d1 = SqliteStore::compute_day_bucket(p_now - 86400, 4);
        // Leave d2 as an intentional open rest day to prove rolling consistency does NOT reset to 0!
        const std::string d3 = SqliteStore::compute_day_bucket(p_now - 3 * 86400, 4);
        const std::string d4 = SqliteStore::compute_day_bucket(p_now - 4 * 86400, 4);
        CHECK(adb.add_session_log(SessionLog{0, d0, p_now - 1800, p_now - 300, 1500, "Physics Dynamics", LifeBucket::Work, Strictness::L2_Focused, false, true, "block", false}));
        CHECK(adb.add_session_log(SessionLog{0, d1, p_now - 88000, p_now - 86500, 1500, "C++ Core", LifeBucket::Work, Strictness::L2_Focused, false, true, "block", false}));
        // 5-min start that extended into 20 min flow on d3
        CHECK(adb.add_session_log(SessionLog{0, d3, p_now - 260000, p_now - 258800, 1200, "Tiny Breakthrough", LifeBucket::Hobby, Strictness::L1_Gentle, true, true, "block", true}));
        // Partial session on d4 (4 min) -> counts as light day & focus time
        CHECK(adb.add_session_log(SessionLog{0, d4, p_now - 346000, p_now - 345760, 240, "Partial Effort", LifeBucket::Work, Strictness::L1_Gentle, false, false, "block", false}));

        // Pure Hobby activity on d5 (20 min Blender) must qualify a day even with 0 Work!
        const std::string d5 = SqliteStore::compute_day_bucket(p_now - 5 * 86400, 4);
        CHECK(adb.insert_activity_events_bulk({
            ActivityEvent{0, d5, p_now - 432000, p_now - 430800, "blender.exe", "sculpt.blend", "", "", "Hobby", LifeBucket::Hobby, false}
        }) == 1);

        // Milestones: habit_done + shelf_progress + off_duty
        CHECK(adb.add_milestone_event(MilestoneEvent{0, d0, p_now - 200, "habit_done", "Stretch", "After Block"}));
        CHECK(adb.add_milestone_event(MilestoneEvent{0, d0, p_now - 150, "shelf_progress", "Frieren", "Ep 13"}));
        CHECK(adb.add_milestone_event(MilestoneEvent{0, d0, p_now - 100, "off_duty", "Off-Duty Mode", ""}));

        // Service quota adherence: 10m used vs 15m limit on d0 -> within quota!
        ServiceGroup qsvc = make_svc("svc_q", "Short-Form", 900, "", "", "^https://(www\\.)?tiktok\\.com/", "");
        CHECK(adb.upsert_service_group(qsvc));
        CHECK(adb.add_usage_span(UsageSpan{"sp_q0", "svc_q", "win-pc", d0, p_now - 900, p_now - 300, false}));

        auto b60 = SqliteStore::compute_recent_day_buckets(p_now, 60, 4);
        auto sess60 = adb.list_session_logs(b60);
        auto act60 = adb.list_activity_events(b60);
        auto miles60 = adb.list_milestone_events(b60);
        auto spans60 = adb.list_usage_spans(b60);
        auto svcs = adb.list_service_groups();

        ProgressOptions popts{};
        popts.range_days = 7;
        popts.consistency_window_days = 20;
        popts.consistency_target_pct = 75;
        popts.daily_baseline_minutes = 15;

        auto prog = ActivityTracker::compute_progress(p_now, 4, popts, sess60, act60, miles60, svcs, spans60);
        CHECK(prog.completed_blocks == 3);
        CHECK(prog.partial_sessions == 1);
        CHECK(prog.tiny_starts == 1);
        CHECK(prog.tiny_breakthroughs == 1);
        CHECK(prog.tiny_breakthrough_seconds == 1200);
        CHECK(prog.focus_seconds == 4440);
        // Qualified days: d0 (block), d1 (block), d3 (block), d5 (20m Hobby) = 4 despite gap on d2!
        CHECK(prog.qualified_days == 4);
        CHECK(prog.light_days >= 1); // d4 partial session
        CHECK(prog.consistency_window_days == 20);
        CHECK(prog.consistency_target_days == 15);
        CHECK(prog.rolling_days.size() == 20);
        CHECK(prog.daily_14d.size() == 14);
        CHECK(prog.daily_14d.back().completed_blocks == 1);
        CHECK(prog.habits_done == 1 && prog.top_habit_anchor == "After Block");
        CHECK(prog.shelf_advances == 1);
        CHECK(prog.off_duty_evenings == 1);
        CHECK(prog.quota_tracked_days >= 1 && prog.quota_within_days == prog.quota_tracked_days);
        CHECK(!prog.best_focus_window.empty());

        // All-time range (range_days = 0, empty day_buckets query) must include history older than 60 days!
        const int64_t old_ts = p_now - 90 * 86400;
        const std::string d90 = SqliteStore::compute_day_bucket(old_ts, 4);
        CHECK(adb.add_session_log(SessionLog{0, d90, old_ts - 1800, old_ts, 1800, "Legacy Session", LifeBucket::Work, Strictness::L2_Focused, false, true, "block", false}));
        CHECK(adb.insert_activity_events_bulk({
            ActivityEvent{0, d90, old_ts - 1800, old_ts, "Code.exe", "legacy.cpp", "", "", "Work", LifeBucket::Work, false}
        }) == 1);
        CHECK(adb.add_milestone_event(MilestoneEvent{0, d90, old_ts, "shelf_progress", "Old Book", "Ch 5"}));
        auto all_sess = adb.list_session_logs({});
        auto all_acts = adb.list_activity_events({});
        auto all_miles = adb.list_milestone_events({});
        auto all_spans = adb.list_usage_spans({});
        ProgressOptions all_opts = popts;
        all_opts.range_days = 0; // All time
        auto prog_all = ActivityTracker::compute_progress(p_now, 4, all_opts, all_sess, all_acts, all_miles, svcs, all_spans);
        CHECK(prog_all.completed_blocks == 4);
        CHECK(prog_all.focus_seconds == 6240);
        CHECK(prog_all.shelf_advances == 2);
        CHECK(prog_all.prior_drift_seconds == -1);
        auto sum_all = ActivityTracker::summarize(all_acts);
        CHECK(sum_all.work_seconds >= 1800);
    }

    // 10. Phase 5: GuardEngine honest service matching, quota enforcement & Focused/Lockdown rules
    {
        ServiceGroup discord = make_svc("svc_disc", "Discord", 900, "Discord.exe", "", "^https://discord\\.com/", "");
        std::vector<ServiceGroup> svcs{discord};
        std::vector<CategoryRule> rules;
        DecisionCache cache;
        ActiveSession idle_sess{};
        std::unordered_map<std::string, int64_t> used_under{{"svc_disc", 300}};
        std::unordered_map<std::string, int64_t> used_over{{"svc_disc", 900}};

        // Under limit & no strict block -> Allowed with honest matched-quota reason
        auto d1 = GuardEngine::evaluate({"Discord.exe", "#general - Discord", "", ""}, idle_sess, svcs, used_under, rules, cache, false);
        CHECK(d1.verdict == GuardVerdict::Allow);
        CHECK(d1.source == "quota");
        CHECK(d1.matched_service_id == "svc_disc");

        // Over daily limit -> Blocked by real quota!
        auto d2 = GuardEngine::evaluate({"Discord.exe", "#general - Discord", "", ""}, idle_sess, svcs, used_over, rules, cache, false);
        CHECK(d2.verdict == GuardVerdict::Block);
        CHECK(d2.source == "quota");

        // 0-minute service limit -> always blocked immediately even at 0 seconds used!
        ServiceGroup full_blk = make_svc("svc_x", "X / Twitter", 0, "", "", "^https://(www\\.)?x\\.com", "");
        std::vector<ServiceGroup> svcs_zero{discord, full_blk};
        auto d_zero = GuardEngine::evaluate({"chrome.exe", "Home / X", "x.com", "https://x.com"}, idle_sess, svcs_zero, used_under, rules, cache, false);
        CHECK(d_zero.verdict == GuardVerdict::Block);
        CHECK(d_zero.source == "quota");
        CHECK(d_zero.reason.find("0 min limit") != std::string::npos);

        // A limit on the browser app counts on its blank tab too (the phone passes the app name as
        // the title there); a site limit still leaves the blank tab usable
        {
            ServiceGroup app = make_svc("svc_chrome", "Chrome", 0, "", "", "", "^com\\.android\\.chrome$");
            const GuardTarget blank{"browser", "Chrome", "", "", "com.android.chrome"};
            auto on_app = GuardEngine::evaluate(blank, idle_sess, {app}, used_under, rules, cache, false);
            CHECK(on_app.verdict == GuardVerdict::Block);
            auto on_site = GuardEngine::evaluate(blank, idle_sess, svcs_zero, used_under, rules, cache, false);
            CHECK(on_site.verdict == GuardVerdict::Allow);
        }

        // Utility Access knows Android's mail and maps by package
        {
            ServiceGroup all = make_svc("svc_all", "All", 0, "", "", "", "^com\\.");
            const GuardTarget mail{"com.google.android.gm", "Gmail", "", "", "com.google.android.gm"};
            CHECK(GuardEngine::evaluate(mail, idle_sess, {all}, used_under, rules, cache, true).source == "utility-unlock");
            CHECK(GuardEngine::evaluate(mail, idle_sess, {all}, used_under, rules, cache, false).verdict == GuardVerdict::Block);
        }

        // Each rule kind matches only its own field (the report: a terminal titled "WhatsApp backup
        // restore" counted toward a limit that only named WhatsApp.Root.exe)
        {
            ServiceGroup wa = make_svc("svc_wa", "WhatsApp", 900, "WhatsApp.Root.exe", "", "", "");
            const std::vector<ServiceGroup> one{wa};
            const auto hit = GuardEngine::find_matching_service(one, {"WhatsApp.Root.exe", "WhatsApp", "", ""});
            CHECK(hit && hit->match.kind == MatchKind::Exe && hit->match.text == "WhatsApp.Root.exe");
            CHECK(!GuardEngine::find_matching_service(one, {"alacritty.exe", "WhatsApp backup restore", "", ""}));
            CHECK(!GuardEngine::find_matching_service(one, {"chrome.exe", "WhatsApp", "web.whatsapp.com", "https://web.whatsapp.com/"}));
            // Case-sensitive: the exact file name only
            CHECK(!GuardEngine::find_matching_service(one, {"whatsapp.root.exe", "WhatsApp", "", ""}));
            CHECK(!GuardEngine::find_matching_service(one, {"WhatsApp.Root", "WhatsApp", "", ""}));

            // Several exe names; a title rule; regexes are searched anywhere and never ignore case
            wa.rules.exe = "WhatsApp.Root.exe, WhatsApp.exe";
            wa.rules.title = "^WhatsApp$";
            const std::vector<ServiceGroup> two{wa};
            CHECK(GuardEngine::find_matching_service(two, {"WhatsApp.exe", "", "", ""}));
            const auto by_title = GuardEngine::find_matching_service(two, {"zen.exe", "WhatsApp — Zen Browser", "", ""});
            CHECK(by_title && by_title->match.kind == MatchKind::Title && by_title->match.text == "WhatsApp"); // browser name cleaned
            CHECK(!GuardEngine::find_matching_service(two, {"alacritty.exe", "WhatsApp backup restore", "", ""}));
            CHECK(!GuardEngine::find_matching_service(two, {"zen.exe", "whatsapp", "", ""}));
            wa.rules.title = "WhatsApp";
            const std::vector<ServiceGroup> loose{wa};
            CHECK(GuardEngine::find_matching_service(loose, {"alacritty.exe", "WhatsApp backup restore", "", ""}));

            // URL rules only see real URLs (browser extension or Android), never a title or a domain guess
            ServiceGroup web = make_svc("svc_web", "WhatsApp Web", 900, "", "", "^https://web\\.whatsapp\\.com/", "");
            const std::vector<ServiceGroup> w1{web};
            const auto by_url = GuardEngine::find_matching_service(w1, {"browser", "WhatsApp", "", "https://web.whatsapp.com/"});
            CHECK(by_url && by_url->match.kind == MatchKind::Url && by_url->match.text == "https://web.whatsapp.com/");
            CHECK(!GuardEngine::find_matching_service(w1, {"zen.exe", "https://web.whatsapp.com/", "web.whatsapp.com", ""}));
            CHECK(!GuardEngine::find_matching_service(w1, {"browser", "WhatsApp", "", "https://WEB.whatsapp.com/"}));

            // Android: packages are searched; exe names never apply to an Android target
            ServiceGroup droid = make_svc("svc_d", "WhatsApp", 900, "WhatsApp.Root.exe", "", "", "^com\\.whatsapp$");
            const std::vector<ServiceGroup> droids{droid};
            GuardTarget pkg{};
            pkg.app_exe = pkg.package = "com.whatsapp";
            const auto by_pkg = GuardEngine::find_matching_service(droids, pkg);
            CHECK(by_pkg && by_pkg->match.kind == MatchKind::Package);
            pkg.app_exe = pkg.package = "com.whatsapp.w4b";
            CHECK(!GuardEngine::find_matching_service(droids, pkg));
            GuardTarget droid_exe{};
            droid_exe.app_exe = droid_exe.package = "WhatsApp.Root.exe";
            CHECK(!GuardEngine::find_matching_service(droids, droid_exe));

            // The strongest match wins: an app named by one service beats another service's title rule
            ServiceGroup term_title = make_svc("svc_a", "Chat Words", 900, "", "Discord", "", "");
            const std::vector<ServiceGroup> ranked{term_title, discord};
            const auto best = GuardEngine::find_matching_service(ranked, {"Discord.exe", "#general - Discord", "", ""});
            CHECK(best && best->service.id == "svc_disc" && best->match.kind == MatchKind::Exe);

            // A service with no rules matches nothing, not even its own name
            ServiceGroup bare = make_svc("svc_bare", "Discord", 900, "", "", "", "");
            CHECK(!GuardEngine::find_matching_service({bare}, {"Discord.exe", "Discord", "", ""}));

            // Validation: the field to fix and why, in dialog order
            CHECK(rule_match::problem(bare.rules).message == "Fill in at least one rule to match.");
            CHECK(rule_match::problem(make_svc("a", "a", 0, "WhatsApp", "", "", "").rules).field == MatchKind::Exe);
            CHECK(rule_match::problem(make_svc("a", "a", 0, "C:\\Apps\\WhatsApp.exe", "", "", "").rules).field == MatchKind::Exe);
            CHECK(rule_match::problem(make_svc("a", "a", 0, "EXCEL.EXE", "", "", "").rules).message.empty());
            const RulesProblem paren = rule_match::problem(make_svc("a", "a", 0, "", "Discord (bot", "", "").rules);
            CHECK(paren.field == MatchKind::Title && paren.message == "Window titles: a parenthesis is not closed.");
            CHECK(rule_match::problem(make_svc("a", "a", 0, "", "", "*x", "").rules).field == MatchKind::Url);
            CHECK(rule_match::problem(make_svc("a", "a", 0, "", ".*", "", "").rules).message ==
                  "Window titles: this pattern matches everything.");
            CHECK(rule_match::problem(make_svc("a", "a", 0, "", "", "", "^com\\.whatsapp$").rules).message.empty());
            // An invalid pattern saved elsewhere never matches (and never throws)
            CHECK(!GuardEngine::find_matching_service({make_svc("a", "a", 0, "", "(", "", "")}, {"x.exe", "(", "", ""}));
            // A long title is tested on its first 512 bytes
            const std::string long_title = std::string(600, 'a') + "WhatsApp";
            CHECK(!GuardEngine::find_matching_service(loose, {"alacritty.exe", long_title, "", ""}));

            CHECK(rule_match::exe_names(" WhatsApp.Root.exe,,Discord.exe ; WhatsApp.Root.exe") ==
                  (std::vector<std::string>{"WhatsApp.Root.exe", "Discord.exe"}));

            // Preview: what the rules would have counted, per app, field and matched text
            const std::vector<ActivityEvent> week{
                ActivityEvent{0, "d", 0, 600, "WhatsApp.Root.exe", "WhatsApp", "", "", "Fun", LifeBucket::Fun, false},
                ActivityEvent{0, "d", 600, 900, "WhatsApp.Root.exe", "WhatsApp", "", "", "Fun", LifeBucket::Fun, false},
                ActivityEvent{0, "d", 900, 1020, "alacritty.exe", "WhatsApp backup restore", "", "", "Work", LifeBucket::Work, false},
                ActivityEvent{0, "d", 1020, 1500, "Code.exe", "main.cpp", "", "", "Work", LifeBucket::Work, false},
                ActivityEvent{0, "d", 1500, 1900, "AFK", "Away from keyboard", "", "", "AFK", LifeBucket::Rest, true}};
            const auto windows = rule_match::window_times(week);
            CHECK(windows.size() == 3); // the two WhatsApp events are one window; AFK is skipped
            const MatchPreview strict = rule_match::preview(two.front().rules, windows, 4);
            CHECK(strict.total_seconds == 900 && strict.rows.size() == 1 && strict.rows[0].kind == MatchKind::Exe);
            const MatchPreview wide = rule_match::preview(loose.front().rules, windows, 4);
            CHECK(wide.total_seconds == 1020 && wide.rows.size() == 2);
            CHECK(wide.rows[1].kind == MatchKind::Title && wide.rows[1].app == "alacritty.exe" && wide.rows[1].text == "WhatsApp");
            CHECK(rule_match::describe(MatchKind::Title, "alacritty.exe", "WhatsApp") ==
                  "Window title \xE2\x80\x9CWhatsApp\xE2\x80\x9D in alacritty.exe");
            CHECK(rule_match::describe(MatchKind::Exe, "WhatsApp.Root.exe", "WhatsApp.Root.exe") == "WhatsApp.Root.exe");

            // Today's breakdown per service, from the spans' reasons (exempt time left out)
            const auto by_svc = rule_match::counted({
                UsageSpan{"s1", "svc_wa", "pc", "d", 0, 300, false, "exe", "WhatsApp.Root.exe", "WhatsApp.Root.exe"},
                UsageSpan{"s2", "svc_wa", "pc", "d", 400, 1000, false, "title", "WhatsApp", "alacritty.exe"},
                UsageSpan{"s3", "svc_wa", "pc", "d", 1000, 1100, false, "exe", "WhatsApp.Root.exe", "WhatsApp.Root.exe"},
                UsageSpan{"s4", "svc_wa", "pc", "d", 2000, 9000, true, "exe", "WhatsApp.Root.exe", "WhatsApp.Root.exe"}});
            const auto& wa_rows = by_svc.at("svc_wa");
            CHECK(wa_rows.size() == 2 && wa_rows[0].kind == MatchKind::Title && wa_rows[0].seconds == 600 && wa_rows[1].seconds == 400);
            const auto mins = [](int64_t s) { return std::to_string(s / 60) + " min"; };
            CHECK(rule_match::row_subtitle(wa, &wa_rows, 1, mins) ==
                  "Today: Window title \xE2\x80\x9CWhatsApp\xE2\x80\x9D in alacritty.exe (10 min), 1 more");
            CHECK(rule_match::row_subtitle(wa, nullptr, 2, mins) == rule_match::rules_summary(wa.rules));

            // The block card explains a title match, the one a user may not expect
            GuardDecision by_title_dec{};
            by_title_dec.verdict = GuardVerdict::Block;
            by_title_dec.source = "quota";
            by_title_dec.quota_used_sec = by_title_dec.quota_limit_sec = 900;
            by_title_dec.service_match = RuleMatch{MatchKind::Title, "WhatsApp"};
            CHECK(GuardEngine::block_prompt(by_title_dec, "WhatsApp", idle_sess, 0, "Sound is muted.").message ==
                  "Daily limit reached. Counted by its window title (\xE2\x80\x9CWhatsApp\xE2\x80\x9D). Sound is muted.");

            // Old free-text lists become separate rules; history restores an exe's real case
            ServiceGroup mig{};
            mig.name = "Mixed";
            mig.rules = rule_match::from_service_links("whatsapp.root.exe, https://www.x.com, youtube.com/shorts, com.whatsapp, discord, steam",
                                                       {"WhatsApp.Root.exe", "Discord.exe"});
            CHECK(mig.rules.exe == "WhatsApp.Root.exe, Discord.exe");
            CHECK(mig.rules.package == "^com\\.whatsapp$");
            CHECK(mig.rules.title == "\\bsteam\\b");
            CHECK(rule_match::problem(mig.rules).message.empty());
            const std::vector<ServiceGroup> migs{mig};
            CHECK(GuardEngine::find_matching_service(migs, {"browser", "Home", "", "https://x.com/home"}));
            CHECK(GuardEngine::find_matching_service(migs, {"browser", "Home", "", "https://mobile.x.com"}));
            CHECK(!GuardEngine::find_matching_service(migs, {"browser", "Home", "", "https://notx.com/"}));
            CHECK(GuardEngine::find_matching_service(migs, {"browser", "Shorts", "", "https://www.youtube.com/shorts/abc"}));
            CHECK(!GuardEngine::find_matching_service(migs, {"browser", "Video", "", "https://www.youtube.com/watch?v=1"}));
            CHECK(rule_match::from_service_links("Reddit", {}).title == "\\bReddit\\b");

            // Exclusions: a filled exclude field wins over any match, whatever its kind
            ServiceGroup yt = make_svc("svc_y", "YouTube", 900, "", "YouTube", "^https://(www\\.)?youtube\\.com/", "");
            yt.rules.not_title = "YouTube Music";
            const GuardTarget clip{"browser", "Cats - YouTube", "", "https://www.youtube.com/watch?v=1"};
            const GuardTarget song{"browser", "Song - YouTube Music", "", "https://www.youtube.com/watch?v=2"};
            CHECK(rule_match::match(yt.rules, clip).kind == MatchKind::Url);
            CHECK(!rule_match::match(yt.rules, song)); // the URL matches, the title is excluded
            CHECK(rule_match::excluded_by(yt.rules, song).kind == MatchKind::Title);
            CHECK(!GuardEngine::find_matching_service({yt}, song));
            yt.rules.not_exe = "vlc.exe";
            CHECK(!rule_match::match(yt.rules, GuardTarget{"vlc.exe", "YouTube clip", "", ""}));
            CHECK(rule_match::match(yt.rules, GuardTarget{"mpv.exe", "YouTube clip", "", ""}));
            CHECK(!rule_match::match(yt.rules, GuardTarget{"mpv.exe", "youtube clip", "", ""})); // case-sensitive here too
            // A service whose exclusion applies leaves the window to the next service
            const ServiceGroup music = make_svc("svc_m", "Music", 0, "", "Music", "", "");
            CHECK(GuardEngine::find_matching_service({yt, music}, song)->service.id == "svc_m");
            // Android: packages are excluded by pattern; exe names never apply there
            MatchRules google{};
            google.package = "^com\\.google\\.";
            google.not_package = "^com\\.google\\.android\\.apps\\.docs$";
            google.not_exe = "com.google.android.youtube";
            CHECK(rule_match::match(google, rule_match::activity_target("com.google.android.youtube", "", "")).kind == MatchKind::Package);
            CHECK(!rule_match::match(google, rule_match::activity_target("com.google.android.apps.docs", "", "")));

            // Problems name the exclude field; exclusions alone match nothing
            MatchRules bad = yt.rules;
            bad.not_title = "(";
            const RulesProblem bad_ex = rule_match::problem(bad);
            CHECK(bad_ex.field == MatchKind::Title && bad_ex.exclude && bad_ex.message == "Window titles, except: a parenthesis is not closed.");
            bad.not_title = ".*";
            CHECK(rule_match::problem(bad).exclude);
            MatchRules only_ex{};
            only_ex.not_title = "Music";
            CHECK(!rule_match::has_rules(only_ex) && rule_match::has_exclusions(only_ex));
            CHECK(rule_match::problem(only_ex).field == MatchKind::None && !rule_match::problem(only_ex).message.empty());
            CHECK(!rule_match::match(only_ex, clip));

            // The preview counts excluded time apart, by what excluded it
            const std::vector<WindowTime> yt_week{{"chrome.exe", "Cats - YouTube", "https://www.youtube.com/watch?v=1", 600},
                                                  {"chrome.exe", "Song - YouTube Music", "https://www.youtube.com/watch?v=2", 240},
                                                  {"Code.exe", "main.cpp", "", 900}};
            const MatchPreview split_week = rule_match::preview(yt.rules, yt_week, 4);
            CHECK(split_week.total_seconds == 600 && split_week.rows.size() == 1);
            CHECK(split_week.excluded_seconds == 240 && split_week.excluded_rows.size() == 1);
            CHECK(split_week.excluded_rows[0].kind == MatchKind::Title && split_week.excluded_rows[0].text == "YouTube Music");
            CHECK(rule_match::rules_summary(yt.rules) ==
                  "Title YouTube,  URL ^https://(www\\.)?youtube\\.com/,  except vlc.exe,  except title YouTube Music");

            // Suggested apps: exes and packages from activity, longest first
            const auto apps = rule_match::recent_apps(yt_week);
            CHECK(apps.size() == 2 && apps[0].app == "Code.exe" && apps[1].app == "chrome.exe" && apps[1].seconds == 840);
            MatchRules picked{};
            rule_match::add_app(picked, "Code.exe");
            rule_match::add_app(picked, "Discord.exe");
            rule_match::add_app(picked, "Code.exe");
            rule_match::add_app(picked, "com.discord");
            rule_match::add_app(picked, "com.whatsapp");
            rule_match::add_app(picked, "com.discord");
            CHECK(picked.exe == "Code.exe, Discord.exe");
            CHECK(picked.package == "^com\\.discord$|^com\\.whatsapp$");
            CHECK(rule_match::lists_app(picked, "com.whatsapp") && !rule_match::lists_app(picked, "com.whatsapp.w4b"));
            CHECK(rule_match::problem(picked).message.empty());

            CHECK(rule_match::matches_summary(yt.rules) == "Title YouTube,  URL ^https://(www\\.)?youtube\\.com/");
            CHECK(rule_match::exclusions_summary(yt.rules) == "Except vlc.exe,  except title YouTube Music");
            CHECK(rule_match::exclusions_summary(picked).empty());

            // A click on an app or site in the activity lists finds its rule, or starts one
            CHECK(rule_match::names_activity(picked, "Discord.exe", false) && !rule_match::names_activity(picked, "Disc.exe", false));
            const MatchRules site = rule_match::rules_for_activity("youtube.com", true);
            CHECK(rule_match::names_activity(site, "youtube.com", true) && !rule_match::names_activity(site, "notyoutube.com", true));
            CHECK(rule_match::rules_for_activity("com.discord", false).package == "^com\\.discord$");
            CHECK(!rule_match::has_rules(rule_match::rules_for_activity("Windows", false)));

            // Whitelists: empty is fine; a whole browser needs an exclusion
            CHECK(rule_match::allowed_problem(MatchRules{}).message.empty());
            MatchRules chrome{};
            chrome.exe = "chrome.exe";
            CHECK(rule_match::allowed_problem(chrome).field == MatchKind::Exe);
            CHECK(!rule_match::match_allowed(chrome, {"chrome.exe", "Cats - YouTube", "", ""}));
            chrome.not_title = "YouTube";
            CHECK(rule_match::allowed_problem(chrome).message.empty());
            CHECK(rule_match::match_allowed(chrome, {"chrome.exe", "Lecture 4", "", ""}));
            CHECK(!rule_match::match_allowed(chrome, {"chrome.exe", "Cats - YouTube", "", ""}));

            // Categories use the same matcher; a page recorded without its URL goes by its site
            CategoryRule study{"cr1", {}, "Study", LifeBucket::Work, 10};
            study.rules.url = "^https://(www\\.)?youtube\\.com/";
            study.rules.not_title = "Music";
            CHECK(ActivityTracker::classify("chrome.exe", "Lecture - YouTube", "youtube.com", "https://www.youtube.com/watch?v=3", false, {study}).category == "Study");
            CHECK(ActivityTracker::classify("chrome.exe", "YouTube Music", "youtube.com", "https://www.youtube.com/watch?v=4", false, {study}).category == "Fun");
            CHECK(ActivityTracker::classify("chrome.exe", "Lecture - YouTube", "youtube.com", "", false, {study}).category == "Study");
            CategoryRule wa_cat{"cr2", {}, "Chat", LifeBucket::Fun, 10};
            wa_cat.rules.exe = "WhatsApp.Root.exe";
            CHECK(ActivityTracker::classify("WhatsApp.Root.exe", "WhatsApp", "", "", false, {wa_cat}).category == "Chat");
            CHECK(ActivityTracker::classify("alacritty.exe", "WhatsApp backup restore", "", "", false, {wa_cat}).category != "Chat");

            // Old whitelists: apps in their real case, sites as URLs, words in titles or site names
            const std::vector<std::string> seen{"Code.exe", "Discord.exe", "chrome.exe", "com.discord"};
            const MatchRules wl = rule_match::from_allowed_apps("code.exe, discord, chrome.exe, wikipedia.org, com.discord, physics", seen);
            CHECK(wl.exe == "Code.exe, Discord.exe"); // the browser never let anything through
            CHECK(wl.package == "^com\\.discord$");
            CHECK(rule_match::allowed_problem(wl).message.empty());
            CHECK(rule_match::match_allowed(wl, {"browser", "Entropy", "", "https://en.wikipedia.org/wiki/Entropy"}));
            CHECK(rule_match::match_allowed(wl, {"notepad.exe", "Physics notes", "", ""}));
            CHECK(rule_match::match_allowed(wl, {"browser", "Q&A", "", "https://physics.stackexchange.com/q/1"}));
            CHECK(!rule_match::match_allowed(wl, {"browser", "Home", "", "https://x.com/"}));
            CHECK(rule_match::from_allowed_apps("", seen) == MatchRules{});

            // Old category patterns, by what they were matched against
            CHECK(rule_match::from_category_pattern("discord", "exe", seen) == (MatchRules{"Discord.exe", "", "", "^com\\.discord$", "", "", "", ""}));
            CHECK(rule_match::from_category_pattern("Blender.exe", "exe", seen).exe == "Blender.exe");
            CHECK(rule_match::from_category_pattern("krita", "exe", seen).exe == "krita.exe");
            CHECK(rule_match::from_category_pattern("youtube.com", "domain", seen).url == rule_match::site_pattern("youtube.com"));
            CHECK(rule_match::from_category_pattern("hacker news", "title", seen).title == "[Hh]acker [Nn]ews");
            const MatchRules any = rule_match::from_category_pattern("discord", "any", seen);
            CHECK(any.exe == "Discord.exe" && any.title == "[Dd]iscord" && any.url == "^https?://[^/?#]*discord");
            CHECK(rule_match::problem(any).message.empty());

            // Rule tester input: a bare domain is tested as its page; an Android package as a package
            CHECK(GuardEngine::target_from_query("web.whatsapp.com").url == "https://web.whatsapp.com");
            CHECK(GuardEngine::target_from_query("com.whatsapp", true).package == "com.whatsapp");
            CHECK(GuardEngine::target_from_query("com.whatsapp").package.empty());
            CHECK(GuardEngine::target_from_query("WhatsApp backup restore").window_title == "WhatsApp backup restore");
        }

        // Unconfigured app when idle -> Allowed (never fake "Blocked 84% decision-1"!)
        auto d3 = GuardEngine::evaluate({"notepad.exe", "notes.txt", "", ""}, idle_sess, svcs, used_under, rules, cache, false);
        CHECK(d3.verdict == GuardVerdict::Allow);
        CHECK(d3.source == "local-allow");

        // During Focused Work block -> Mindless Drift blocked, Work allowed, pinned override works
        ActiveSession foc{};
        foc.active = true;
        foc.running = true;
        foc.title = "Study Physics";
        foc.bucket = LifeBucket::Work;
        foc.strictness = Strictness::L2_Focused;

        auto d4 = GuardEngine::evaluate({"chrome.exe", "Home / X", "x.com", "https://x.com"}, foc, svcs, used_under, rules, cache, false);
        CHECK(d4.verdict == GuardVerdict::Block);
        CHECK(d4.source == "tier0-drift");

        auto d5 = GuardEngine::evaluate({"Code.exe", "main.cpp", "", ""}, foc, svcs, used_under, rules, cache, false);
        CHECK(d5.verdict == GuardVerdict::Allow);

        // System-safe app never blocked
        auto d6 = GuardEngine::evaluate({"lucent.exe", "Guard - Lucent", "", ""}, foc, svcs, used_over, rules, cache, false);
        CHECK(d6.verdict == GuardVerdict::Allow);
        CHECK(d6.source == "system");

        // Coalesced UsageSpan tracker accumulates delta in RAM without per-second DB writes
        GuardEngine ge;
        const int64_t t0 = 1765800000;
        const std::optional<MatchedService> disc_app = MatchedService{discord, RuleMatch{MatchKind::Exe, "Discord.exe"}};
        CHECK(!ge.tick_usage_span(t0, "2026-12-15", "win-pc", disc_app, "Discord.exe", false, false).has_value());
        for (int s = 5; s <= 45; s += 5) {
            CHECK(!ge.tick_usage_span(t0 + s, "2026-12-15", "win-pc", disc_app, "Discord.exe", false, false).has_value());
        }
        CHECK(ge.open_span_extra_seconds("svc_disc", "2026-12-15") == 45);
        auto fin = ge.tick_usage_span(t0 + 46, "2026-12-15", "win-pc", std::nullopt, "", false, false);
        CHECK(fin.has_value());
        CHECK(fin->end_epoch_s - fin->start_epoch_s == 46);
        CHECK(fin->match_kind == "exe" && fin->match_text == "Discord.exe" && fin->match_app == "Discord.exe");

        // A span records why it counted: the same service through another app or rule starts a new span
        const std::optional<MatchedService> disc_title = MatchedService{discord, RuleMatch{MatchKind::Title, "Discord"}};
        CHECK(!ge.tick_usage_span(t0 + 100, "2026-12-15", "win-pc", disc_app, "Discord.exe", false, false));
        const auto split = ge.tick_usage_span(t0 + 110, "2026-12-15", "win-pc", disc_title, "alacritty.exe", false, false);
        CHECK(split && split->match_kind == "exe" && split->end_epoch_s == t0 + 110);
        const auto last = ge.finalize_open_span(t0 + 130);
        CHECK(last && last->match_kind == "title" && last->match_text == "Discord" && last->match_app == "alacritty.exe");

        // Stored and read back with the span
        SqliteStore sdb;
        CHECK(sdb.open(":memory:", /*seed_if_empty=*/false));
        CHECK(sdb.add_usage_span(*last));
        const auto spans = sdb.list_usage_spans({"2026-12-15"});
        CHECK(spans.size() == 1 && spans[0].match_kind == "title" && spans[0].match_text == "Discord" &&
              spans[0].match_app == "alacritty.exe");
        ServiceGroup stored_rules = make_svc("svc_r", "WhatsApp", 900, "WhatsApp.Root.exe", "^WhatsApp$",
                                             "^https://web\\.whatsapp\\.com/", "^com\\.whatsapp$");
        stored_rules.rules.not_exe = "WhatsApp.Beta.exe";
        stored_rules.rules.not_title = "backup";
        stored_rules.rules.not_url = "/business";
        stored_rules.rules.not_package = "w4b";
        CHECK(sdb.upsert_service_group(stored_rules));
        const auto back = sdb.list_service_groups();
        CHECK(back.size() == 1 && back[0].rules == stored_rules.rules);
    }

    // 10b. Usage check-ins: a pause every N minutes below the daily limit, answered once each
    {
        CHECK(UsageCheckins::marks_reached(0, 600, 3600) == 0);
        CHECK(UsageCheckins::marks_reached(599, 600, 3600) == 0);
        CHECK(UsageCheckins::marks_reached(600, 600, 3600) == 1);
        CHECK(UsageCheckins::marks_reached(3000, 600, 3600) == 5);
        CHECK(UsageCheckins::marks_reached(3600, 600, 3600) == 5);  // the limit itself is the block's
        CHECK(UsageCheckins::marks_reached(9000, 600, 3600) == 5);
        CHECK(UsageCheckins::marks_reached(2500, 600, 2700) == 4);  // 45 min: 10, 20, 30, 40
        CHECK(UsageCheckins::marks_reached(1200, 0, 3600) == 0);    // off
        CHECK(UsageCheckins::marks_reached(1200, 600, 0) == 0);     // always blocked
        CHECK(UsageCheckins::marks_reached(1200, 600, 600) == 0);   // interval >= limit

        ServiceGroup disc = make_svc("svc_disc", "Discord", 3600, "Discord.exe", "", "^https://discord\\.com/", "", false, 600);
        UsageCheckins ck;
        CHECK(ck.due(disc, 0, "2026-12-18") == 0);       // first look starts from what's passed
        CHECK(ck.due(disc, 599, "2026-12-18") == 0);
        CHECK(ck.due(disc, 600, "2026-12-18") == 1);
        CHECK(ck.due(disc, 600, "2026-12-18") == 1);     // waits until answered
        ck.acknowledge("svc_disc", 1);
        CHECK(ck.due(disc, 600, "2026-12-18") == 0);
        CHECK(ck.due(disc, 1199, "2026-12-18") == 0);
        CHECK(ck.due(disc, 1200, "2026-12-18") == 2);
        ck.acknowledge("svc_disc", 2);
        ck.acknowledge("svc_disc", 1);                   // an old answer never rewinds
        CHECK(ck.due(disc, 1250, "2026-12-18") == 0);
        CHECK(ck.due(disc, 3600, "2026-12-18") == 5);    // jumped ahead (other device): one check-in, not three
        ck.acknowledge("svc_disc", 5);
        CHECK(ck.due(disc, 3700, "2026-12-18") == 0);

        // A restart mid-day replays nothing; the next mark still comes
        UsageCheckins fresh;
        CHECK(fresh.due(disc, 1380, "2026-12-18") == 0);
        CHECK(fresh.due(disc, 1800, "2026-12-18") == 3);
        // A new day starts over; changing the interval doesn't fire for marks already passed
        CHECK(fresh.due(disc, 0, "2026-12-19") == 0);
        CHECK(fresh.due(disc, 600, "2026-12-19") == 1);
        ServiceGroup disc5 = disc;
        disc5.checkin_every_sec = 300;
        CHECK(fresh.due(disc5, 650, "2026-12-19") == 0);
        CHECK(fresh.due(disc5, 900, "2026-12-19") == 3);
        // Off: never due
        ServiceGroup off = disc;
        off.id = "svc_off";
        off.checkin_every_sec = 0;
        CHECK(fresh.due(off, 0, "2026-12-19") == 0);
        CHECK(fresh.due(off, 3000, "2026-12-19") == 0);

        // Card text, shared by the desktop shield and the browser extension
        const GuardPrompt cp = GuardEngine::checkin_prompt(disc, 1200);
        CHECK(cp.checkin);
        CHECK(cp.title == "Discord");
        CHECK(cp.meta == "20 / 60 min");
        CHECK(cp.message == "40 minutes left today.");
        CHECK(cp.meter_used_sec == 1200 && cp.meter_limit_sec == 3600 && cp.meter_step_sec == 600);
        CHECK(GuardEngine::checkin_prompt(disc, 3540).message == "1 minute left today.");

        ActiveSession idle{};
        std::vector<ServiceGroup> svcs{disc};
        std::vector<CategoryRule> rules;
        DecisionCache cache;
        const auto at_limit = GuardEngine::evaluate({"Discord.exe", "#general - Discord", "", ""}, idle, svcs,
                                                    {{"svc_disc", 3600}}, rules, cache, false);
        CHECK(at_limit.verdict == GuardVerdict::Block);
        const GuardPrompt bp = GuardEngine::block_prompt(at_limit, "Discord", idle, 600, "Sound is muted.");
        CHECK(!bp.checkin);
        CHECK(bp.meta == "60 / 60 min");
        CHECK(bp.message == "Daily limit reached. Sound is muted.");
        CHECK(bp.meter_used_sec == 3600 && bp.meter_step_sec == 600);

        ServiceGroup xg = make_svc("svc_x", "X / Twitter", 0, "", "", "^https://(www\\.)?x\\.com", "");
        const auto always = GuardEngine::evaluate({"chrome.exe", "Home / X", "x.com", "https://x.com"}, idle,
                                                  {xg}, {}, rules, cache, false);
        const GuardPrompt ap = GuardEngine::block_prompt(always, "X / Twitter", idle, 0, "");
        CHECK(ap.meta.empty() && ap.meter_limit_sec == 0);
        CHECK(ap.message == "Always blocked by its service limit.");

        ActiveSession foc{};
        foc.active = true; foc.running = true; foc.title = "Study Physics";
        foc.bucket = LifeBucket::Work; foc.strictness = Strictness::L2_Focused;
        GuardDecision unclear{};
        unclear.verdict = GuardVerdict::Block;
        unclear.source = "cache";
        unclear.reason = "Unclear if this is on task (55%)";
        const GuardPrompt up = GuardEngine::block_prompt(unclear, "Discord", foc, 0, "");
        CHECK(up.meta == "Focused");
        CHECK(up.message == "Unclear if this is on task (55%)");
        GuardDecision drift = unclear;
        drift.reason = "Mindless Drift blocked during Study Physics (Focused)";
        CHECK(GuardEngine::block_prompt(drift, "x.com", foc, 0, "").meta.empty()); // already in the reason

        // Stored with the limit; an old database gains the column with check-ins off
        SqliteStore cdb;
        CHECK(cdb.open(":memory:", /*seed_if_empty=*/false));
        CHECK(cdb.upsert_service_group(disc));
        auto stored = cdb.list_service_groups();
        CHECK(stored.size() == 1 && stored[0].checkin_every_sec == 600);
        disc.checkin_every_sec = 0;
        CHECK(cdb.upsert_service_group(disc));
        CHECK(cdb.list_service_groups()[0].checkin_every_sec == 0);

        sqlite3* raw = nullptr;
        const char* uri = "file:lucent_checkin_mig?mode=memory&cache=shared";
        CHECK(sqlite3_open_v2(uri, &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_URI, nullptr) == SQLITE_OK);
        CHECK(sqlite3_exec(raw,
            "CREATE TABLE service_groups (id TEXT PRIMARY KEY, name TEXT NOT NULL, links_summary TEXT NOT NULL DEFAULT '', "
            "daily_limit_sec INTEGER NOT NULL DEFAULT 900, sitting_limit_sec INTEGER NOT NULL DEFAULT 300, "
            "cooldown_sec INTEGER NOT NULL DEFAULT 1800, reset_hour_local INTEGER NOT NULL DEFAULT 4, "
            "exempt_when_on_task INTEGER NOT NULL DEFAULT 0);"
            "INSERT INTO service_groups (id, name, links_summary, daily_limit_sec) VALUES ('old', 'Reddit', 'reddit.com', 900);",
            nullptr, nullptr, nullptr) == SQLITE_OK);
        {
            SqliteStore old_db;
            CHECK(old_db.open(uri, /*seed_if_empty=*/false));
            auto olds = old_db.list_service_groups();
            CHECK(olds.size() == 1 && olds[0].name == "Reddit" && olds[0].checkin_every_sec == 0);
            // Its old links list became a URL rule, and the old column is gone
            CHECK(olds[0].rules == (MatchRules{"", "", "^https?://([^/?#]*\\.)?reddit\\.com([/:?#]|$)", "", "", "", "", ""}));
            CHECK(old_db.upsert_service_group(olds[0]));
        }
        {
            sqlite3_stmt* st = nullptr;
            CHECK(sqlite3_prepare_v2(raw, "SELECT links_summary FROM service_groups;", -1, &st, nullptr) != SQLITE_OK);
            sqlite3_finalize(st);
            SqliteStore again;
            CHECK(again.open(uri, /*seed_if_empty=*/false));
            CHECK(again.list_service_groups().at(0).rules.url == "^https?://([^/?#]*\\.)?reddit\\.com([/:?#]|$)");
        }
        sqlite3_close(raw);
    }

    // 10b. All-time clicks: stored, kept across days, and started from the click heatmap on an old database
    {
        SqliteStore tdb;
        CHECK(tdb.open(":memory:", /*seed_if_empty=*/false));
        SqliteStore::PersistedTelemetry t{};
        t.day_bucket = "2026-12-20";
        t.clicks_today = 12;
        t.clicks_total = 4321;
        CHECK(tdb.save_telemetry(t));
        CHECK(tdb.load_telemetry("2026-12-20").clicks_total == 4321);
        const auto next_day = tdb.load_telemetry("2026-12-21");
        CHECK(next_day.clicks_today == 0 && next_day.clicks_total == 4321);

        sqlite3* raw = nullptr;
        const char* uri = "file:lucent_clicks_mig?mode=memory&cache=shared";
        CHECK(sqlite3_open_v2(uri, &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_URI, nullptr) == SQLITE_OK);
        CHECK(sqlite3_exec(raw,
            "CREATE TABLE telemetry_state (id INTEGER PRIMARY KEY CHECK (id = 1), day_bucket TEXT NOT NULL DEFAULT '', "
            "mouse_meters_today REAL NOT NULL DEFAULT 0.0, mouse_meters_total REAL NOT NULL DEFAULT 0.0, "
            "keystrokes_today INTEGER NOT NULL DEFAULT 0, keystrokes_total INTEGER NOT NULL DEFAULT 0, "
            "clicks_today INTEGER NOT NULL DEFAULT 0, shipped_blocks_total INTEGER NOT NULL DEFAULT 0, "
            "focus_seconds_today INTEGER NOT NULL DEFAULT 0, key_heat_csv TEXT NOT NULL DEFAULT '', "
            "mouse_grid_csv TEXT NOT NULL DEFAULT '', move_grid_blob BLOB, click_grid_blob BLOB);",
            nullptr, nullptr, nullptr) == SQLITE_OK);
        std::vector<float> grid(SqliteStore::PersistedTelemetry::kHeatCells, 0.0f);
        grid[3] = 20.0f; grid[100] = 15.0f; grid[500] = 2.0f;
        sqlite3_stmt* ins = nullptr;
        CHECK(sqlite3_prepare_v2(raw, "INSERT INTO telemetry_state (id, day_bucket, clicks_today, click_grid_blob) VALUES (1, '2026-12-21', 5, ?);",
                                 -1, &ins, nullptr) == SQLITE_OK);
        sqlite3_bind_blob(ins, 1, grid.data(), static_cast<int>(grid.size() * sizeof(float)), SQLITE_TRANSIENT);
        CHECK(sqlite3_step(ins) == SQLITE_DONE);
        sqlite3_finalize(ins);
        {
            SqliteStore old_db;
            CHECK(old_db.open(uri, /*seed_if_empty=*/false));
            const auto mt = old_db.load_telemetry("2026-12-21");
            CHECK(mt.clicks_total == 37 && mt.clicks_today == 5);
        }
        sqlite3_close(raw);
    }

    // 11. Repeating schedules, per-block app whitelists, and exact-page website caching
    {
        SqliteStore rdb;
        CHECK(rdb.open(":memory:", /*seed_if_empty=*/false));
        const int64_t ref_now = static_cast<int64_t>(std::time(nullptr));
        const int today_wday = SchedulerEngine::local_wday(ref_now);
        const int tomorrow_wday = (today_wday + 1) % 7;

        // Bitmask & label checks
        CHECK(repeat_mask_label(0) == "Once");
        CHECK(repeat_mask_label(0x7Fu) == "Daily");
        CHECK(repeat_mask_label(0x3Eu) == "Weekdays");
        CHECK(repeat_mask_label(0x41u) == "Weekends");
        CHECK(repeat_mask_label(static_cast<uint8_t>((1u << 1) | (1u << 3) | (1u << 5))) == "Mon, Wed, Fri");

        TaskBlock rep{};
        rep.id = "t_rep";
        rep.title = "Study Physics";
        rep.start_time = "19:00";
        rep.end_time = "20:00";
        rep.duration_minutes = 60;
        rep.bucket = LifeBucket::Work;
        rep.strictness = Strictness::L2_Focused;
        rep.repeat = RepeatRule::weekly(static_cast<uint8_t>((1u << today_wday) | (1u << tomorrow_wday)));
        rep.allowed.exe = "Code.exe";
        rep.allowed.not_title = "Settings";
        CHECK(rdb.upsert_task(rep));

        // An approved app joins the block's whitelist once, by its exact name; its exclusions stay
        CHECK(rdb.add_task_allowed_app("t_rep", "Code.exe"));
        CHECK(rdb.add_task_allowed_app("t_rep", "blender.exe"));
        auto loaded = rdb.get_task("t_rep");
        CHECK(loaded.has_value());
        CHECK(loaded->repeat == rep.repeat);
        CHECK(loaded->allowed.exe == "Code.exe, blender.exe" && loaded->allowed.not_title == "Settings");
        CHECK(!rdb.add_task_allowed_app("t_missing", "blender.exe"));

        // Starting and completing a repeating task marks last_completed_day without permanently retiring it
        SchedulerEngine rsched(rdb);
        CHECK(rsched.start_task("t_rep", false, ref_now));
        CHECK(rsched.session().allowed == loaded->allowed);
        CHECK(rsched.session().context_cluster == "Study Physics");

        // Per-block whitelist overrides service quotas & drift at Tier 0
        ServiceGroup bl_svc = make_svc("svc_bl", "Blender", 0, "blender.exe", "", "", "");
        std::vector<ServiceGroup> rsvcs{bl_svc};
        std::vector<CategoryRule> rrules;
        DecisionCache rcache;
        std::unordered_map<std::string, int64_t> rused;

        auto dwl = GuardEngine::evaluate({"blender.exe", "physics_sim.blend", "", ""}, rsched.session(), rsvcs, rused, rrules, rcache, false);
        CHECK(dwl.verdict == GuardVerdict::Allow);
        CHECK(dwl.source == "task-whitelist");

        // Exact URL/page/title cache rule for websites (ONLY approved page allowed; new URL/page/title misses cache!)
        GuardTarget page1{"chrome.exe", "MIT 8.01 Lecture 1 - YouTube", "youtube.com", "https://www.youtube.com/watch?v=MIT801#t=10"};
        GuardTarget page2{"chrome.exe", "Funny Cats - YouTube", "youtube.com", "https://www.youtube.com/watch?v=CATS99"};
        CHECK(GuardEngine::is_web_target(page1));
        CHECK(!GuardEngine::is_web_target({"blender.exe", "sim.blend", "", ""}));

        // Pin page1 as approved by Tier 4 (no domain whitelisting!)
        GuardEntry page1_pin{};
        page1_pin.context_cluster = GuardEngine::session_context_cluster(rsched.session());
        page1_pin.target = GuardEngine::build_cache_target(page1);
        page1_pin.verdict = GuardVerdict::Allow;
        page1_pin.confidence = 0.94f;
        page1_pin.source = "hydrogen";
        page1_pin.pinned = true;
        rcache.put(page1_pin, &rdb);

        auto dp1 = GuardEngine::evaluate(page1, rsched.session(), rsvcs, rused, rrules, rcache, false);
        CHECK(dp1.verdict == GuardVerdict::Allow);
        CHECK(dp1.source == "hydrogen");
        CHECK(!dp1.needs_ai_check);

        // New URL/page/title on the same website misses page1's cache and requests Tier 3 -> Tier 4
        auto dp2 = GuardEngine::evaluate(page2, rsched.session(), rsvcs, rused, rrules, rcache, false);
        CHECK(dp2.source == "local-allow");
        CHECK(dp2.needs_ai_check);
        CHECK(dp2.cache_target == GuardEngine::build_cache_target(GuardEngine::enrich_target(page2)));

        // Tier 3 check failed (offline): page2 blocks from the in-memory set only, and keeps retrying
        const std::string rctx = GuardEngine::session_context_cluster(rsched.session());
        std::unordered_set<std::string> offline{DecisionCache::normalize_key(rctx, dp2.cache_target)};
        auto dp2_off = GuardEngine::evaluate(page2, rsched.session(), rsvcs, rused, rrules, rcache, false, &offline);
        CHECK(dp2_off.verdict == GuardVerdict::Block);
        CHECK(dp2_off.source == "offline");
        CHECK(dp2_off.needs_ai_check);
        CHECK(dp2_off.reason.find("Offline") == 0);
        CHECK(!rcache.lookup(rctx, dp2.cache_target).has_value()); // never cached
        // Other targets and pinned pages are unaffected by page2's offline block
        CHECK(GuardEngine::evaluate(page1, rsched.session(), rsvcs, rused, rrules, rcache, false, &offline).verdict == GuardVerdict::Allow);
        // Once the set is cleared (check succeeded), page2 is back to allow-while-checking
        offline.clear();
        CHECK(GuardEngine::evaluate(page2, rsched.session(), rsvcs, rused, rrules, rcache, false, &offline).source == "local-allow");

        // Offline blocks only apply during Focused/Lockdown Work blocks
        ActiveSession idle_rs{};
        std::unordered_set<std::string> offline_idle{DecisionCache::normalize_key(
            GuardEngine::session_context_cluster(idle_rs), GuardEngine::build_cache_target(page2))};
        CHECK(GuardEngine::evaluate(page2, idle_rs, rsvcs, rused, rrules, rcache, false, &offline_idle).verdict == GuardVerdict::Allow);

        // Desktop app check: uncertain Tier 3 result is cached as a Block with a clear reason...
        DecisionCache ucache;
        GuardTarget amb_app{"Discord.exe", "Study group - Discord", "", ""};
        GuardEntry amb_entry{};
        amb_entry.context_cluster = rctx;
        amb_entry.target = GuardEngine::build_cache_target(GuardEngine::enrich_target(amb_app));
        amb_entry.verdict = GuardVerdict::Allow;
        amb_entry.confidence = 0.55f;
        amb_entry.source = "decision-2";
        ucache.put(GuardEngine::resolve_tier3_entry(amb_entry), nullptr);
        auto d_unc = GuardEngine::evaluate(amb_app, rsched.session(), rsvcs, rused, rrules, ucache, false);
        CHECK(d_unc.verdict == GuardVerdict::Block);
        CHECK(d_unc.source == "decision-2");
        CHECK(!d_unc.needs_ai_check);
        CHECK(d_unc.reason == "Unclear if this is on task (55%)");
        // ...and an approved Tier 4 appeal pin on the same key lifts it
        GuardEntry amb_pin = amb_entry;
        amb_pin.verdict = GuardVerdict::Allow;
        amb_pin.confidence = 0.94f;
        amb_pin.source = "hydrogen";
        amb_pin.category = "on_task_override";
        amb_pin.pinned = true;
        ucache.put(amb_pin, nullptr);
        CHECK(GuardEngine::evaluate(amb_app, rsched.session(), rsvcs, rused, rrules, ucache, false).verdict == GuardVerdict::Allow);

        // Browser titles: browser name and unread counters are stripped; browser-only titles are empty
        CHECK(ActivityTracker::clean_browser_title("Thermodynamics - Wikipedia \xE2\x80\x94 Zen Browser") == "Thermodynamics - Wikipedia");
        CHECK(ActivityTracker::clean_browser_title("(3) Solving the heat equation - YouTube - Google Chrome") == "Solving the heat equation - YouTube");
        CHECK(ActivityTracker::clean_browser_title("Docs - Microsoft\xE2\x80\x8B Edge") == "Docs");
        CHECK(ActivityTracker::clean_browser_title("Thermodynamics - Wikipedia") == "Thermodynamics - Wikipedia");
        CHECK(ActivityTracker::clean_browser_title("Zen Browser").empty());
        CHECK(ActivityTracker::clean_browser_title("Mozilla Firefox").empty());
        CHECK(ActivityTracker::is_browser_internal_title("Add-ons Manager"));
        CHECK(ActivityTracker::is_browser_internal_title(""));
        CHECK(!ActivityTracker::is_browser_internal_title("Thermodynamics - Wikipedia"));

        // Desktop window and extension tab produce the same page key (one Tier 3 verdict serves both)
        const std::string thermo_url = "https://en.wikipedia.org/wiki/Thermodynamics";
        GuardTarget thermo_win{"zen.exe", "Thermodynamics - Wikipedia \xE2\x80\x94 Zen Browser", "en.wikipedia.org", thermo_url};
        GuardTarget thermo_tab{"browser", "Thermodynamics - Wikipedia", "", thermo_url};
        auto d_thermo_win = GuardEngine::evaluate(thermo_win, rsched.session(), rsvcs, rused, rrules, rcache, false);
        auto d_thermo_tab = GuardEngine::evaluate(thermo_tab, rsched.session(), rsvcs, rused, rrules, rcache, false);
        CHECK(!d_thermo_win.cache_target.empty());
        CHECK(d_thermo_win.cache_target == d_thermo_tab.cache_target);
        // Wikipedia is not auto-allowed during a focus block: each article gets a relevance check
        CHECK(d_thermo_win.needs_ai_check);
        CHECK(d_thermo_tab.needs_ai_check);

        // An off-topic article on the same site is blocked by its own Tier 3 verdict; the on-topic one is allowed
        DecisionCache wcache;
        GuardTarget game_tab{"browser", "The Operative: No One Lives Forever - Wikipedia", "",
                             "https://en.wikipedia.org/wiki/The_Operative:_No_One_Lives_Forever"};
        GuardEntry thermo_ok{rctx, d_thermo_win.cache_target, GuardVerdict::Allow, 0.97f, "decision-2", "study_research", false};
        GuardEntry game_blk{rctx, GuardEngine::build_cache_target(GuardEngine::enrich_target(game_tab)),
                            GuardVerdict::Block, 0.98f, "decision-2", "distraction", false};
        wcache.put(thermo_ok, nullptr);
        wcache.put(game_blk, nullptr);
        CHECK(GuardEngine::evaluate(thermo_tab, rsched.session(), rsvcs, rused, rrules, wcache, false).verdict == GuardVerdict::Allow);
        CHECK(GuardEngine::evaluate(thermo_win, rsched.session(), rsvcs, rused, rrules, wcache, false).verdict == GuardVerdict::Allow);
        CHECK(GuardEngine::evaluate(game_tab, rsched.session(), rsvcs, rused, rrules, wcache, false).verdict == GuardVerdict::Block);

        // A user-defined rule still allows a whole site locally
        std::vector<CategoryRule> wiki_rule{CategoryRule{"r_wiki", MatchRules{"", "", "^https://en\\.wikipedia\\.org/", "", "", "", "", ""}, "Work", LifeBucket::Work, 10}};
        auto d_wiki_rule = GuardEngine::evaluate(game_tab, rsched.session(), rsvcs, rused, wiki_rule, rcache, false);
        CHECK(d_wiki_rule.verdict == GuardVerdict::Allow);
        CHECK(!d_wiki_rule.needs_ai_check);

        // A browser in the block's allowed apps does not whitelist every page...
        ActiveSession zen_sess = rsched.session();
        zen_sess.allowed = MatchRules{"zen.exe, Code.exe", "", "", "", "", "", "", ""};
        auto d_zen = GuardEngine::evaluate(game_tab, zen_sess, rsvcs, rused, rrules, wcache, false);
        CHECK(d_zen.source != "task-whitelist");
        CHECK(d_zen.verdict == GuardVerdict::Block);
        CHECK(GuardEngine::evaluate(thermo_win, zen_sess, rsvcs, rused, rrules, rcache, false).source != "task-whitelist");
        // ...while desktop apps and explicit sites in the list still are
        CHECK(GuardEngine::evaluate({"Code.exe", "main.cpp", "", ""}, zen_sess, rsvcs, rused, rrules, rcache, false).source == "task-whitelist");
        zen_sess.allowed = MatchRules{"", "", "^https://en\\.wikipedia\\.org/", "", "", "", "", ""};
        CHECK(GuardEngine::evaluate(game_tab, zen_sess, rsvcs, rused, rrules, wcache, false).source == "task-whitelist");
        // An excluded page is not allowed by the list, so it is judged like any other
        zen_sess.allowed.not_title = "Operative";
        CHECK(GuardEngine::evaluate(game_tab, zen_sess, rsvcs, rused, rrules, wcache, false).verdict == GuardVerdict::Block);
        CHECK(GuardEngine::evaluate(thermo_tab, zen_sess, rsvcs, rused, rrules, rcache, false).source == "task-whitelist");
        // With an exclusion, a whole browser may be allowed
        zen_sess.allowed = MatchRules{"zen.exe", "", "", "", "", "Operative", "", ""};
        CHECK(GuardEngine::evaluate(thermo_win, zen_sess, rsvcs, rused, rrules, rcache, false).source == "task-whitelist");

        // Browser UI pages (no URL) are allowed without a Tier 3 check
        auto d_addons = GuardEngine::evaluate({"zen.exe", "Add-ons Manager \xE2\x80\x94 Zen Browser", "", ""},
                                              rsched.session(), rsvcs, rused, rrules, rcache, false);
        CHECK(d_addons.verdict == GuardVerdict::Allow);
        CHECK(!d_addons.needs_ai_check);
        CHECK(GuardEngine::evaluate({"zen.exe", "Zen Browser", "", ""}, rsched.session(), rsvcs, rused, rrules, rcache, false).verdict == GuardVerdict::Allow);

        // An empty target is never checked or matched against the cache
        DecisionCache ecache;
        ecache.put(GuardEntry{rctx, "", GuardVerdict::Block, 0.5f, "decision-2", "uncertain", false}, nullptr);
        auto d_empty = GuardEngine::evaluate({"", "", "", ""}, rsched.session(), rsvcs, rused, rrules, ecache, false);
        CHECK(d_empty.verdict == GuardVerdict::Allow);
        CHECK(!d_empty.needs_ai_check);

        // Tier 3 is asked about the page's topic, not its site
        const std::string topic_req = GeminiClient::build_guard_decision_request(
            "Study Physics", "", thermo_url, "Thermodynamics - Wikipedia");
        CHECK(topic_req.find("not the site it is on") != std::string::npos);

        // If YouTube also has a Service Quota, page1 stays allowed (pinned) while page2 is blocked
        ServiceGroup yt_svc = make_svc("svc_yt", "YouTube", 900, "", "", "^https://(www\\.)?youtube\\.com/", "", true);
        std::vector<ServiceGroup> rsvcs_yt{bl_svc, yt_svc};
        CHECK(GuardEngine::evaluate(page1, rsched.session(), rsvcs_yt, rused, rrules, rcache, false).verdict == GuardVerdict::Allow);
        CHECK(GuardEngine::evaluate(page2, rsched.session(), rsvcs_yt, rused, rrules, rcache, false).verdict == GuardVerdict::Block);

        // Complete today's occurrence of repeating task -> done today, still scheduled for tomorrow!
        const std::string today_b = SqliteStore::compute_day_bucket(ref_now, 4);
        const std::string tomorrow_b = SqliteStore::compute_day_bucket(ref_now + 86400, 4);
        rsched.complete_active(ref_now);
        auto after_done = rdb.get_task("t_rep");
        CHECK(after_done.has_value());
        CHECK(!after_done->completed);
        CHECK(task_completed_for_day(*after_done, today_b));
        CHECK(!task_completed_for_day(*after_done, tomorrow_b));
        const int64_t next_fire = SchedulerEngine::next_epoch_for_task(*after_done, ref_now, 4);
        CHECK(next_fire > ref_now);

        // New session tomorrow checks SQLite DecisionCache & still allows page1 while page2 re-triggers Tier 3
        DecisionCache fresh_cache;
        fresh_cache.load_from_store(rdb);
        CHECK(rsched.start_task("t_rep", true, ref_now + 86400)); // Even in 5-min mode, context_cluster stays "Study Physics"!
        auto dp1_next = GuardEngine::evaluate(page1, rsched.session(), rsvcs, rused, rrules, fresh_cache, false);
        CHECK(dp1_next.verdict == GuardVerdict::Allow);
        CHECK(!dp1_next.needs_ai_check);
        auto dp2_next = GuardEngine::evaluate(page2, rsched.session(), rsvcs, rused, rrules, fresh_cache, false);
        CHECK(dp2_next.needs_ai_check);
    }

    // Session restore keeps 5-min mode; stopping a block does not resurrect it on next launch
    {
        SqliteStore sdb;
        CHECK(sdb.open(":memory:", /*seed_if_empty=*/false));
        TaskBlock tb{};
        tb.id = "t_restore";
        tb.title = "Write report";
        tb.duration_minutes = 50;
        CHECK(sdb.upsert_task(tb));
        const int64_t t0 = static_cast<int64_t>(std::time(nullptr));

        SchedulerEngine a(sdb);
        CHECK(a.start_task("t_restore", /*tiny_5min=*/true, t0));
        SchedulerEngine b(sdb); // "restart"
        b.sync_from_store(t0 + 5);
        CHECK(b.session().active && b.session().tiny_mode);
        CHECK(b.session().total_seconds == 300);
        CHECK(b.session().title == "Write report (5 min)");
        CHECK(b.session().context_cluster == "Write report");

        b.stop_active(t0 + 10, /*log_partial=*/false);
        SchedulerEngine c2(sdb);
        c2.sync_from_store(t0 + 20);
        CHECK(!c2.session().active);

        // Ad-hoc sessions replace the stored active block too
        CHECK(a.start_task("t_restore", false, t0));
        a.start_ad_hoc("Quick focus", "", "", LifeBucket::Work, Strictness::L1_Gentle, 10, PadConfig{}, false, t0);
        SchedulerEngine d(sdb);
        d.sync_from_store(t0 + 30);
        CHECK(!d.session().active);

        // Day buckets follow the scheduler's own reset hour
        SchedulerEngine e(sdb, 6);
        CHECK(e.reset_hour() == 6);
        CHECK(e.day_bucket(t0) == SqliteStore::compute_day_bucket(t0, 6));
    }
    // Shared JSON reader: \uXXXX (incl. surrogate pairs) decodes to UTF-8, keys inside values are skipped
    {
        const std::string j = R"({"note":"\"url\": decoy","url":"https://a.com/\u00e9","t":"\ud83d\ude00 \u4e2d","n":-2.5e1,"b":true,"o":{"k":1}})";
        CHECK(text::json_string(j, "url").value_or("") == "https://a.com/\xC3\xA9");
        CHECK(text::json_string(j, "t").value_or("") == "\xF0\x9F\x98\x80 \xE4\xB8\xAD");
        CHECK(text::json_number(j, "n").value_or(0) == -25.0);
        CHECK(text::json_bool(j, "b").value_or(false));
        CHECK(text::json_object(j, "o").value_or("") == R"({"k":1})");
        CHECK(!text::json_number(j, "k", /*top_level_only=*/true).has_value());
        CHECK(text::json_number(j, "k").value_or(0) == 1.0);
        CHECK(text::json_unescape("\\ud800x") == "\xEF\xBF\xBDx"); // lone surrogate -> U+FFFD
        CHECK(text::json_unescape("\\u12") == "\\u12");          // truncated escape kept verbatim

        // ActivityWatch import keeps non-ASCII titles intact
        const std::string aw = R"({"events":[{"timestamp":"2026-12-15T10:00:00Z","duration":60,"data":{"app":"code.exe","title":"Caf\u00e9 notes"}}]})";
        const auto evs = ActivityTracker::import_activitywatch_json(aw, 4, {});
        CHECK(evs.size() == 1 && evs[0].window_title == "Caf\xC3\xA9 notes");
    }

    // One privacy list for activity, browser and keystroke telemetry
    CHECK(ActivityTracker::is_sensitive_window("firefox.exe", "Mozilla Firefox Private Browsing"));
    CHECK(ActivityTracker::is_sensitive_window("Dashlane.exe", "Vault"));
    CHECK(ActivityTracker::is_sensitive_window("chrome.exe", "Reset password - Example"));
    CHECK(!ActivityTracker::is_sensitive_window("code.exe", "main.cpp - Lucent"));

    // Rule-tester input parsing is shared by desktop and Android
    CHECK(GuardEngine::target_from_query("Steam.exe").app_exe == "Steam.exe");
    CHECK(GuardEngine::target_from_query("Steam.exe").domain.empty());
    CHECK(GuardEngine::target_from_query("https://www.youtube.com/x").domain == "youtube.com");
    CHECK(GuardEngine::target_from_query("reddit.com").domain == "reddit.com");
    // 12. Repeat rules: calendar math, RRULE text, plain words, series days, COUNT/UNTIL and one-day changes
    {
        CHECK(days_from_civil(1970, 1, 1) == 0);
        CHECK(weekday_of(0) == 4); // Thursday
        const int64_t d18 = days_from_civil(2026, 12, 18);
        CHECK(weekday_of(d18) == 5); // Friday
        int y = 0, m = 0, d = 0;
        civil_from_days(days_from_civil(2028, 2, 29), y, m, d);
        CHECK(y == 2028 && m == 2 && d == 29);
        int64_t parsed = 0;
        CHECK(parse_day_key("2026-12-18", parsed) && parsed == d18);
        CHECK(!parse_day_key("2026-02-30", parsed));
        CHECK(!parse_day_key("26-12-18", parsed));
        CHECK(day_key(d18) == "2026-12-18");
        CHECK(monday_of(d18) == days_from_civil(2026, 12, 14));
        CHECK(minute_of_day("9:05") == 545 && minute_of_day("19:30") == 1170);
        CHECK(minute_of_day("24:00") == -1 && minute_of_day("7") == -1 && minute_of_day("") == -1);
        CHECK(short_date(d18, d18) == "Fri 18 Dec");
        CHECK(short_date(days_from_civil(2027, 1, 1), d18) == "Fri 1 Jan 2027");
        CHECK(long_date(d18) == "Friday, 18 December 2026");
        CHECK(weekday_list(0x2A) == "Mon, Wed and Fri");

        // RRULE round trips
        RepeatRule every2 = RepeatRule::weekly(static_cast<uint8_t>((1u << 4) | (1u << 5)), 2);
        every2.end = RepeatEnd::Until;
        every2.until = "2027-01-15";
        CHECK(format_rrule(every2, d18) == "FREQ=WEEKLY;INTERVAL=2;BYDAY=TH,FR;UNTIL=20270115");
        RepeatRule back{};
        CHECK(parse_rrule(format_rrule(every2, d18), back) && back == every2);
        RepeatRule third = RepeatRule::monthly_by(MonthlyBy::NthWeekday);
        CHECK(format_rrule(third, d18) == "FREQ=MONTHLY;BYDAY=FR;BYSETPOS=3");
        CHECK(parse_rrule("FREQ=MONTHLY;BYDAY=FR;BYSETPOS=3", back) && back == third);
        CHECK(parse_rrule("FREQ=MONTHLY;BYDAY=-1FR", back) && back.monthly == MonthlyBy::LastWeekday);
        CHECK(parse_rrule("FREQ=MONTHLY;BYMONTHDAY=18;COUNT=8", back) && back.monthly == MonthlyBy::DayOfMonth &&
              back.end == RepeatEnd::Count && back.count == 8);
        CHECK(parse_rrule("", back) && back.freq == RepeatFreq::None);
        CHECK(!parse_rrule("FREQ=YEARLY", back));

        // Plain words, as the composer and side panel show them
        CHECK(repeat_rule_label(RepeatRule::weekly(0x3E), d18, d18) == "Every weekday");
        CHECK(repeat_rule_label(RepeatRule::daily(), d18, d18) == "Every day");
        CHECK(repeat_rule_label(RepeatRule::daily(2), d18, d18) == "Every 2 days");
        CHECK(repeat_rule_label(every2, d18, d18) == "Every 2 weeks on Thu and Fri, until 15 Jan 2027");
        CHECK(repeat_rule_label(third, d18, d18) == "Monthly on the third Friday");
        CHECK(repeat_rule_label(RepeatRule::weekly(0x02), d18, d18) == "Weekly on Mon");
        CHECK(monthly_by_label(MonthlyBy::NthWeekday, d18) == "Third Friday");
        CHECK(monthly_by_available(MonthlyBy::NthWeekday, d18) && !monthly_by_available(MonthlyBy::LastWeekday, d18));
        CHECK(monthly_by_available(MonthlyBy::LastWeekday, days_from_civil(2026, 12, 25)));
        CHECK(!monthly_by_available(MonthlyBy::NthWeekday, days_from_civil(2026, 12, 29))); // the 5th Tuesday
        CHECK(repeat_rule_problem(RepeatRule::weekly(0), d18) == "Pick at least one day.");
        CHECK(repeat_rule_problem(RepeatRule::daily(100), d18) == "Repeat every 1 to 99 days.");
        RepeatRule early = RepeatRule::daily();
        early.end = RepeatEnd::Until;
        early.until = "2026-12-01";
        CHECK(repeat_rule_problem(early, d18) == "The end date is before the first day.");
        CHECK(repeat_rule_problem(every2, d18).empty());

        auto block = [&](const RepeatRule& r, int64_t first) {
            TaskBlock t{};
            t.id = "rr";
            t.start_time = "14:00";
            t.duration_minutes = 45;
            t.repeat = r;
            t.start_date = day_key(first);
            return t;
        };
        // Every 2 weeks on Thu and Fri from Fri 18 Dec: 18 Dec, 31 Dec, 1 Jan (the week between is off)
        const TaskBlock b2 = block(every2, d18);
        CHECK(next_series_day(b2, d18) == d18);
        CHECK(next_series_day(b2, d18 + 1) == days_from_civil(2026, 12, 31));
        CHECK(next_series_day(b2, days_from_civil(2027, 1, 1)) == days_from_civil(2027, 1, 1));
        CHECK(!series_has_day(b2, days_from_civil(2026, 12, 24)));
        CHECK(!series_has_day(b2, days_from_civil(2026, 12, 17))); // before the first day
        CHECK(next_series_day(b2, days_from_civil(2027, 1, 16)) == kNoDay); // after UNTIL
        // Every 2 days, and day 31 of the month skipping shorter months
        CHECK(series_has_day(block(RepeatRule::daily(2), d18), d18 + 2) && !series_has_day(block(RepeatRule::daily(2), d18), d18 + 1));
        const TaskBlock m31 = block(RepeatRule::monthly_by(MonthlyBy::DayOfMonth), days_from_civil(2026, 12, 31));
        CHECK(next_series_day(m31, days_from_civil(2027, 1, 1)) == days_from_civil(2027, 1, 31));
        CHECK(next_series_day(m31, days_from_civil(2027, 2, 1)) == days_from_civil(2027, 3, 31));
        const TaskBlock last_fri = block(RepeatRule::monthly_by(MonthlyBy::LastWeekday), days_from_civil(2026, 12, 25));
        CHECK(next_series_day(last_fri, days_from_civil(2026, 12, 26)) == days_from_civil(2027, 1, 29));
        // COUNT: Mon and Wed, three times from Mon 14 Dec -> 14, 16, 21 Dec
        RepeatRule thrice = RepeatRule::weekly(static_cast<uint8_t>((1u << 1) | (1u << 3)));
        thrice.end = RepeatEnd::Count;
        thrice.count = 3;
        const TaskBlock b3 = block(thrice, days_from_civil(2026, 12, 14));
        CHECK(series_last_day(b3) == days_from_civil(2026, 12, 21));
        CHECK(series_has_day(b3, days_from_civil(2026, 12, 21)) && !series_has_day(b3, days_from_civil(2026, 12, 23)));

        // One-day changes: a day moved to the next day and later, and a skipped day
        TaskBlock daily = block(RepeatRule::daily(), days_from_civil(2026, 12, 1));
        daily.exceptions.push_back({"2026-12-21", false, "2026-12-22", "16:30", 30});
        daily.exceptions.push_back({"2026-12-23", true, "", "", 0});
        CHECK(occurrences_on(daily, days_from_civil(2026, 12, 21), 0).empty());
        CHECK(occurrences_on(daily, days_from_civil(2026, 12, 23), 0).empty());
        const auto on22 = occurrences_on(daily, days_from_civil(2026, 12, 22), 0);
        CHECK(on22.size() == 2);
        CHECK(!on22[0].moved && on22[0].start_min == 14 * 60 && on22[0].duration_min == 45);
        CHECK(on22[1].moved && on22[1].start_min == 16 * 60 + 30 && on22[1].duration_min == 30);
        CHECK(on22[1].series_day == days_from_civil(2026, 12, 21));
        const Occurrence after = next_occurrence_after(daily, local_epoch_at(days_from_civil(2026, 12, 22), 15 * 60), 0);
        CHECK(after.moved && after.day == days_from_civil(2026, 12, 22));
        // A change to a day the rule no longer has is ignored
        TaskBlock shifted = daily;
        shifted.repeat = RepeatRule::daily(2);
        CHECK(occurrences_on(shifted, days_from_civil(2026, 12, 22), 0).size() == 1); // 21 Dec is no longer a series day

        // Store round trip: the rule, first day and one-day changes are saved with the block
        SqliteStore xdb;
        CHECK(xdb.open(":memory:", false));
        daily.id = "t_ex";
        daily.title = "Changed days";
        CHECK(xdb.upsert_task(daily));
        auto got = xdb.get_task("t_ex");
        CHECK(got.has_value() && got->repeat == daily.repeat && got->start_date == "2026-12-01");
        CHECK(got->exceptions.size() == 2 && got->exceptions[0].day == "2026-12-22" && got->exceptions[1].skipped);
        got->exceptions.pop_back();
        CHECK(xdb.upsert_task(*got));
        CHECK(xdb.get_task("t_ex")->exceptions.size() == 1);
        CHECK(xdb.mark_task_completed_for_day("t_ex", "2026-12-02"));
        CHECK(xdb.mark_task_completed_for_day("t_ex", "2026-12-03"));
        const auto done = xdb.list_task_completions("2026-12-01", "2026-12-02");
        CHECK(done.size() == 1 && done.count("t_ex|2026-12-02") == 1);
        CHECK(!xdb.get_task("t_ex")->completed); // a repeating block never retires
        CHECK(xdb.delete_task("t_ex"));
        CHECK(xdb.upsert_task(daily)); // undo of a delete brings its changes back
        CHECK(xdb.get_task("t_ex")->exceptions.size() == 2);

        // Scheduler: today's day moved from 19:00 to 20:15 fires at 20:15 only, for its own length
        const int64_t now0 = static_cast<int64_t>(std::time(nullptr));
        const int64_t today = local_day_of(now0);
        TaskBlock ev = block(RepeatRule::daily(), today - 7);
        ev.id = "t_move";
        ev.title = "Moved today";
        ev.start_time = "19:00";
        ev.exceptions.push_back({day_key(today), false, day_key(today), "20:15", 20});
        SqliteStore sdb2;
        CHECK(sdb2.open(":memory:", false));
        CHECK(sdb2.upsert_task(ev));
        SchedulerEngine mv(sdb2);
        CHECK(mv.tick(1, local_epoch_at(today, 19 * 60)).fired_reminders.empty());
        const auto fired = mv.tick(1, local_epoch_at(today, 20 * 60 + 15)).fired_reminders;
        CHECK(fired.size() == 1 && fired[0].duration_minutes == 20 && fired[0].trigger_reason == "20:15");
        CHECK(mv.tick(1, local_epoch_at(today + 1, 19 * 60)).fired_reminders.size() == 1); // tomorrow as usual
        // A skipped day: nothing fires and the next start is the day after
        ev.exceptions = {{day_key(today + 2), true, "", "", 0}};
        CHECK(sdb2.upsert_task(ev));
        SchedulerEngine s3(sdb2);
        CHECK(s3.tick(1, local_epoch_at(today + 2, 19 * 60)).fired_reminders.empty());
        CHECK(SchedulerEngine::next_epoch_for_task(ev, local_epoch_at(today + 2, 12 * 60), 4) == local_epoch_at(today + 3, 19 * 60));
        // A dated one-off fires on its date only
        TaskBlock once_d{};
        once_d.id = "t_dated";
        once_d.title = "Dated";
        once_d.start_time = "10:00";
        once_d.start_date = day_key(today + 1);
        CHECK(sdb2.upsert_task(once_d));
        SchedulerEngine s4(sdb2);
        CHECK(s4.tick(1, local_epoch_at(today, 10 * 60)).fired_reminders.empty());
        const auto dated = s4.tick(1, local_epoch_at(today + 1, 10 * 60)).fired_reminders;
        CHECK(dated.size() == 1 && dated[0].source_id == "t_dated");
    }

    std::cout << "All lucent_core + SQLite3 + Scheduler + Activity + Guard tests passed! (PCM peak=" << peak << ")\n";
    return 0;
}
