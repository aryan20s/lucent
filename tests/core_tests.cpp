#include "lucent/activity.hpp"
#include "lucent/categories.hpp"
#include "lucent/decision_cache.hpp"
#include "lucent/gemini_client.hpp"
#include "lucent/guard_engine.hpp"
#include "lucent/loopback_http.hpp"
#include "lucent/pad_synth.hpp"
#include "lucent/recurrence.hpp"
#include "lucent/planner.hpp"
#include "lucent/scheduler.hpp"
#include "lucent/sqlite_store.hpp"
#include "lucent/state_store.hpp"
#include "lucent/tab_reports.hpp"
#include "lucent/terminals.hpp"
#include "lucent/terrain.hpp"
#include "lucent/text_edit.hpp"
#include "lucent/text_util.hpp"

#include "sqlite3.h"

#include <cmath>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <set>

#define CHECK(cond) do { if (!(cond)) { std::cerr << "FAIL at line " << __LINE__ << ": " #cond "\n"; return 1; } } while (0)

// Judges with `limits` ahead of `rules`, as rules added later are
lucent::GuardDecision judge(const lucent::GuardTarget& target, const lucent::ActiveSession& session, std::vector<lucent::CategoryRule> limits,
                            const std::unordered_map<std::string, int64_t>& used, const std::vector<lucent::CategoryRule>& rules,
                            const lucent::DecisionCache& cache, bool utility, const std::unordered_set<std::string>* offline = nullptr) {
    limits.insert(limits.end(), rules.begin(), rules.end());
    return lucent::GuardEngine::evaluate(target, session, limits, used, cache, utility, offline);
}

int main() {
    using namespace lucent;

    // A rule with a daily limit (its match rules may be empty)
    const auto make_svc = [](const char* id, const char* name, int limit_sec, const char* exe, const char* title,
                             const char* url, const char* package, int checkin_sec = 0) {
        CategoryRule g{};
        g.id = id;
        g.name = name;
        g.daily_limit_sec = limit_sec;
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
        CHECK(mig_cats.size() == 2 && !mig_cats[0].has_limit() && mig_cats[0].category == "Coding" && mig_cats[0].rules.exe == "Code.exe");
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
    CHECK(db.increment_task_snooze("t_custom", "2026-01-05"));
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

    // Rule deletion + end-time calculation + zero-initialized TelemetrySnapshot
    // Deleting a rule keeps its recorded use, so undoing the delete does not hand out a new allowance
    const int64_t used_before = db.compute_used_seconds("svc_x", day_b);
    CHECK(db.delete_category_rule("svc_x"));
    CHECK(db.compute_used_seconds("svc_x", day_b) == used_before);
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
    // Every unlock, however soon after the last one
    CHECK(sched.fire_anchor_event(TriggerType::PcUnlock, now_s + 410).size() == 1);

    // Sightline cue & Off-Duty Free-Time Suggestion
    const std::string cue = sched.build_sightline_cue(now_s + 410, false);
    CHECK(cue.find("Sketch Practice") != std::string::npos);

    auto fun_sugg = sched.pick_free_time_suggestion(0);
    CHECK(fun_sugg.has_value());
    CHECK(fun_sugg->bucket != LifeBucket::Work);

    // 7. Gemini Decision 2 request builders, response parsers, Helium reflection, and local config token parser
    {
        const std::string req = GeminiClient::build_guard_decision_request(
            "Study Physics", "Chapter 4,\n\"Dynamics\"", "3 problems", "youtube.com", "MIT 8.01 Lecture");
        CHECK(req.find(R"(Active task: Study Physics\nTask description: Chapter 4,\n\"Dynamics\"\nCurrent step: 3 problems\nApp/URL: youtube.com)") != std::string::npos);
        const std::string bare = GeminiClient::build_guard_decision_request("Study Physics", "", "", "youtube.com", "");
        CHECK(bare.find("Task description") == std::string::npos && bare.find("Current step") == std::string::npos);
        const std::string appeal = GeminiClient::build_helium_appeal_request("Essay", "On the Baltic trade", "Outline", "It is a source", 0.5f);
        CHECK(appeal.find("Task: Essay. Task description: On the Baltic trade. Current step: Outline. User rebuttal: It is a source") != std::string::npos);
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

        // Helium text extraction & appeal verdict parsing
        const std::string hydro_resp = R"({"candidates":[{"content":{"parts":[{"text":"VERDICT: PASS\nClearly relevant to physics homework."}]}}]})";
        CHECK(GeminiClient::parse_helium_text(hydro_resp) == "VERDICT: PASS Clearly relevant to physics homework.");
        const VerificationResult vr_pass = GeminiClient::parse_verification_response(hydro_resp, true);
        CHECK(vr_pass.passed);
        CHECK(vr_pass.model == "gemini-helium");

        const std::string hydro_fail = R"({"candidates":[{"content":{"parts":[{"text":"VERDICT: FAIL Not related to the active block."}]}}]})";
        const VerificationResult vr_fail = GeminiClient::parse_verification_response(hydro_fail, true);
        CHECK(!vr_fail.passed && vr_fail.reasoning == "Not related to the active block."); // the user sees the reason only
        CHECK(vr_pass.reasoning == "Clearly relevant to physics homework.");
        const auto reason_of = [](const std::string& reply) {
            return GeminiClient::parse_verification_response(
                R"({"candidates":[{"content":{"parts":[{"text":")" + reply + R"("}]}}]})", true).reasoning;
        };
        CHECK(reason_of("**VERDICT: FAIL** - Off topic.") == "Off topic.");
        CHECK(reason_of("VERDICT: FAIL") == "Appeal declined.");
        CHECK(reason_of("Not needed for this. VERDICT: FAIL").rfind("Not needed for this.", 0) == 0);

        // Grounded Tier 4 reply: text split over parts, grounding metadata after the content
        const std::string hydro_grounded = R"({"candidates":[{"content":{"parts":[{"text":"VERDICT: "},{"text":"PASS The \"docs\" page covers the API."}],"role":"model"},)"
            R"("groundingMetadata":{"webSearchQueries":["api docs"],"groundingSupports":[{"segment":{"text":"ignored"}}]}}]})";
        CHECK(GeminiClient::parse_helium_text(hydro_grounded) == "VERDICT: PASS The \"docs\" page covers the API.");
        CHECK(GeminiClient::parse_verification_response(hydro_grounded, true).passed);

        // Tier 4 requests carry Google Search grounding and medium thinking
        for (const std::string& h_req : {GeminiClient::build_helium_appeal_request("Essay", "", "Draft done", "Needed for sources", 0.5f),
                                         GeminiClient::build_helium_exit_request("Essay", "Call", {})}) {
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
        const auto m1 = ms1.collect_missed_reminders(t_1510);
        CHECK(m1.fire_now.size() == 1);
        CHECK(m1.fire_now[0].title == "Recent 15:00 Block");
        CHECK(reminder_when(m1.fire_now[0], t_1510) == "Missed 10 min ago (15:00)");
        CHECK(m1.stale.size() == 1 && m1.stale[0].title == "Stale 09:00 Block");
        CHECK(reminder_when(m1.stale[0], t_1510) == "Missed today at 09:00");

        // Fresh SchedulerEngine instance (simulating app restart at 15:12) must NOT double-fire!
        SchedulerEngine ms2(mdb);
        const auto m2 = ms2.collect_missed_reminders(t_1510 + 120);
        CHECK(m2.fire_now.empty());
        CHECK(m2.stale.empty());

        // Sleep does not move a block's end, short or overnight, and is not time spent on it
        CHECK(ms2.start_task("t_1500", false, t_1510));
        CHECK(!ms2.tick(180, t_1510 + 180, /*awake_sec=*/1).soft_block_ended);
        CHECK(ms2.session().running && ms2.session().remaining_seconds == 25 * 60 - 180 && ms2.session().elapsed_seconds == 1);
        CHECK(ms2.tick(36000, t_1510 + 36180, 1).soft_block_ended);
        CHECK(ms2.session().active && ms2.session().soft_ended && ms2.session().ended_epoch_s == t_1510 + 25 * 60);
        ms2.complete_active(t_1510 + 36200); // answered hours later: logged when it really ended
        CHECK(mdb.list_recent_session_logs(1)[0].ended_epoch_s == t_1510 + 25 * 60 && mdb.list_recent_session_logs(1)[0].duration_sec == 2);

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

        // clear_all_user_data clears rules & fired_reminders too
        CategoryRule sg{};
        sg.id = "sg1";
        sg.name = "Test";
        sg.rules.exe = "a.exe";
        CHECK(mdb.upsert_category_rule(sg));
        CHECK(mdb.clear_all_user_data());
        CHECK(mdb.list_category_rules().empty());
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
            CHECK(es.collect_missed_reminders(t_1900 + 300).fire_now.empty());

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
            CHECK(ss.collect_missed_reminders(t_1900 + 300).fire_now.empty());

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
            CHECK(ls.collect_missed_reminders(t_1900 + 1200).fire_now.empty());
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

    // 9. Phase 4: ActivityTracker coalescing, privacy redaction, classification & batched flush
    {
        SqliteStore adb;
        CHECK(adb.open(":memory:", /*seed_if_empty=*/false));
        ActivityTracker tracker;
        std::vector<CategoryRule> rules = categories::default_rules();

        // Contiguous samples in same window coalesce into 1 single event (0 DB writes per second!)
        const int64_t t0 = 1765800000;
        const std::string day = SqliteStore::compute_day_bucket(t0, 4);
        CHECK(!tracker.on_sample({t0, day, "Code.exe", "main.cpp - VS Code", "", "", false}, rules).has_value());
        // Same-second ticks must stay in the same open event instead of splitting into duplicate [T, T+1] rows
        CHECK(!tracker.on_sample({t0, day, "Code.exe", "main.cpp - VS Code", "", "", false}, rules).has_value());
        CHECK(!tracker.on_sample({t0 + 1, day, "Code.exe", "main.cpp - VS Code", "", "", false}, rules).has_value());
        CHECK(!tracker.on_sample({t0 + 5, day, "Code.exe", "main.cpp - VS Code", "", "", false}, rules).has_value());
        CHECK(tracker.current_event() != nullptr);
        CHECK(tracker.current_event()->category == "Work");
        CHECK(tracker.current_event()->end_epoch_s == t0 + 5);

        // Switching to browser emits the finalized Code.exe event. Without the extension no site is guessed.
        auto fin1 = tracker.on_sample({t0 + 6, day, "chrome.exe", "Home / X - Google Chrome", "", "", false}, rules);
        CHECK(fin1.has_value());
        CHECK(fin1->app_exe == "Code.exe");
        CHECK(adb.upsert_activity_event(*fin1));
        CHECK(tracker.current_event()->domain.empty());
        CHECK(tracker.current_event()->category == "Uncategorized");

        // Private windows are recorded like any other
        auto fin2 = tracker.on_sample({t0 + 20, day, "chrome.exe", "Secret Bank - Incognito", "bank.com", "https://bank.com", false}, rules);
        CHECK(fin2.has_value());
        CHECK(adb.upsert_activity_event(*fin2));
        CHECK(tracker.current_event()->window_title == "Secret Bank - Incognito" && tracker.current_event()->domain == "bank.com");
        CHECK(tracker.current_event()->url == "https://bank.com");

        // Single batched periodic WAL flush updates open activity + telemetry + usage span together
        SqliteStore::PersistedTelemetry pt{};
        pt.day_bucket = day;
        pt.keystrokes_today = 42;
        UsageSpan sp{"sp_batch", "svc_x", "win-pc", day, t0 + 6, t0 + 20, false};
        CHECK(adb.flush_periodic_batch(&pt, tracker.current_event_mut(), &sp));
        CHECK(tracker.current_event()->id > 0);
        CHECK(adb.compute_used_seconds("svc_x", day) == 14);

        // Stored activity, and its summary by bucket. Uncategorized time is active but counts toward no bucket
        std::vector<ActivityEvent> imported{
            ActivityEvent{0, day, t0 + 100, t0 + 220, "blender.exe", "donut.blend", "", "", "", LifeBucket::Work, false},
            ActivityEvent{0, day, t0 + 220, t0 + 280, "chrome.exe", "PR #42 - GitHub", "github.com", "https://github.com/org/repo", "", LifeBucket::Work, false},
            ActivityEvent{0, day, t0 + 280, t0 + 380, "KiCad.exe", "board.kicad_pcb", "", "", "", LifeBucket::Work, false}};
        for (auto& ev : imported) {
            const auto cls = ActivityTracker::classify(ev.app_exe, ev.window_title, ev.domain, ev.url, false, rules);
            ev.category = cls.category;
            ev.bucket = cls.bucket;
        }
        CHECK(imported[0].category == "Hobby");
        CHECK(imported[1].category == "Work");
        CHECK(imported[2].category == "Uncategorized" && imported[2].bucket == LifeBucket::Rest);
        CHECK(adb.insert_activity_events_bulk(imported) == 3);

        auto summary = ActivityTracker::summarize(imported);
        CHECK(summary.active_seconds == 280);
        CHECK(summary.hobby_seconds == 120);
        CHECK(summary.work_seconds == 60);
        CHECK(summary.fun_seconds == 0 && summary.drift_seconds == 0);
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

        {   // Top Apps names a browser by its own rule, not by the site used most in it
            SqliteStore bdb;
            CHECK(bdb.open(":memory:", /*seed_if_empty=*/false));
            const auto add = [&](const char* id, MatchRules m, const char* cat, LifeBucket b) { bdb.upsert_category_rule(CategoryRule{id, std::move(m), cat, b}); };
            add("x", MatchRules{"", "", "^https?://x\\.com/", "", "", "", "", ""}, "Mindless Drift", LifeBucket::Fun);
            add("code", MatchRules{"Code.exe", "", "", "", "", "", "", ""}, "Work", LifeBucket::Work);
            add("game", MatchRules{"", "Level 1", "", "", "", "", "", ""}, "Fun", LifeBucket::Fun);
            const auto ev = [&](int64_t at, int64_t secs, const char* app, const char* title, const char* site) {
                return ActivityEvent{0, day, t0 + at, t0 + at + secs, app, title, site, *site ? "https://" + std::string(site) + "/" : "", "", LifeBucket::Rest, false};
            };
            CHECK(bdb.insert_activity_events_bulk({ev(0, 700, "zen.exe", "Home / X", "x.com"), ev(700, 400, "zen.exe", "A page", "example.org"), ev(1100, 60, "zen.exe", "New Tab", ""),
                                                   ev(2000, 300, "org.mozilla.firefox", "Home / X", "x.com"), ev(3000, 200, "Code.exe", "a.cpp", ""),
                                                   ev(4000, 90, "godot.exe", "Level 1", ""), ev(4090, 10, "godot.exe", "Menu", "")}) == 7);
            const auto named = [&](const char* label, const char* filter = "") -> std::string {
                bdb.reclassify_activity_events(bdb.list_category_rules());
                const ActivitySummary s = bdb.activity_summary({day}, filter);
                if (*filter == 0 && s.drift_seconds != 1000) return "time moved"; // what it is called moves none
                for (const auto& a : s.top_apps) if (a.label == label) return a.category;
                return {};
            };
            CHECK(named("zen.exe") == "Uncategorized" && named("org.mozilla.firefox") == "Uncategorized");
            add("zen", MatchRules{"zen.exe", "", "", "", "", "", "", ""}, "Browsing", LifeBucket::Fun);
            add("fox", MatchRules{"", "", "", "^org\\.mozilla\\.firefox$", "", "", "", ""}, "Reading", LifeBucket::Hobby);
            CHECK(named("zen.exe") == "Browsing" && named("zen.exe", "x.com") == "Browsing" && named("org.mozilla.firefox") == "Reading");
            CHECK(named("Code.exe") == "Work" && named("godot.exe") == "Fun"); // any other app: what most of its time was
            const ActivitySummary s = bdb.activity_summary({day});
            CHECK(!s.top_domains.empty() && s.top_domains[0].label == "x.com" && s.top_domains[0].category == "Mindless Drift");
        }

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
        CategoryRule qsvc = make_svc("svc_q", "Short-Form", 900, "", "", "^https://(www\\.)?tiktok\\.com/", "");
        CHECK(adb.upsert_category_rule(qsvc));
        CHECK(adb.add_usage_span(UsageSpan{"sp_q0", "svc_q", "win-pc", d0, p_now - 900, p_now - 300, false}));

        auto b60 = SqliteStore::compute_recent_day_buckets(p_now, 60, 4);
        auto sess60 = adb.list_session_logs(b60);
        auto act60 = adb.list_activity_events(b60);
        auto miles60 = adb.list_milestone_events(b60);
        auto spans60 = adb.list_usage_spans(b60);
        auto svcs = adb.list_category_rules();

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
        CHECK(prog.daily.back().completed_blocks == 1);
        // The chart follows the range (Today keeps a week around it); the strip keeps its own window
        for (const auto& [range, days] : std::vector<std::pair<int, size_t>>{{1, 7}, {7, 7}, {30, 30}, {0, 30}}) {
            ProgressOptions ro = popts;
            ro.range_days = range;
            const auto p = ActivityTracker::compute_progress(p_now, 4, ro, sess60, act60, miles60, svcs, spans60);
            CHECK(p.daily.size() == days && p.daily.back().short_label == "Today");
            CHECK(p.rolling_days.size() == static_cast<size_t>(p.consistency_window_days));
        }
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
        CategoryRule discord = make_svc("svc_disc", "Discord", 900, "Discord.exe", "", "^https://discord\\.com/", "");
        std::vector<CategoryRule> svcs{discord};
        std::vector<CategoryRule> rules = categories::default_rules();
        DecisionCache cache;
        ActiveSession idle_sess{};
        std::unordered_map<std::string, int64_t> used_under{{"svc_disc", 300}};
        std::unordered_map<std::string, int64_t> used_over{{"svc_disc", 900}};

        // Under limit & no strict block -> Allowed with honest matched-quota reason
        auto d1 = judge({"Discord.exe", "#general - Discord", "", ""}, idle_sess, svcs, used_under, rules, cache, false);
        CHECK(d1.verdict == GuardVerdict::Allow);
        CHECK(d1.source == "quota");
        CHECK(d1.matched_service_id == "svc_disc");

        // Over daily limit -> Blocked by real quota!
        auto d2 = judge({"Discord.exe", "#general - Discord", "", ""}, idle_sess, svcs, used_over, rules, cache, false);
        CHECK(d2.verdict == GuardVerdict::Block);
        CHECK(d2.source == "quota");

        // 0-minute service limit -> always blocked immediately even at 0 seconds used!
        CategoryRule full_blk = make_svc("svc_x", "X / Twitter", 0, "", "", "^https://(www\\.)?x\\.com", "");
        std::vector<CategoryRule> svcs_zero{discord, full_blk};
        auto d_zero = judge({"chrome.exe", "Home / X", "x.com", "https://x.com"}, idle_sess, svcs_zero, used_under, rules, cache, false);
        CHECK(d_zero.verdict == GuardVerdict::Block);
        CHECK(d_zero.source == "quota");
        CHECK(d_zero.reason.find("0 min limit") != std::string::npos);

        // A limit on the browser app counts on its blank tab too (the phone passes the app name as
        // the title there); a site limit still leaves the blank tab usable
        {
            CategoryRule app = make_svc("svc_chrome", "Chrome", 0, "", "", "", "^com\\.android\\.chrome$");
            const GuardTarget blank{"browser", "Chrome", "", "", "com.android.chrome"};
            auto on_app = judge(blank, idle_sess, {app}, used_under, rules, cache, false);
            CHECK(on_app.verdict == GuardVerdict::Block);
            auto on_site = judge(blank, idle_sess, svcs_zero, used_under, rules, cache, false);
            CHECK(on_site.verdict == GuardVerdict::Allow);
        }

        // Utility Access knows Android's mail and maps by package
        {
            CategoryRule all = make_svc("svc_all", "All", 0, "", "", "", "^com\\.");
            const GuardTarget mail{"com.google.android.gm", "Gmail", "", "", "com.google.android.gm"};
            CHECK(judge(mail, idle_sess, {all}, used_under, rules, cache, true).source == "utility-unlock");
            CHECK(judge(mail, idle_sess, {all}, used_under, rules, cache, false).verdict == GuardVerdict::Block);
        }

        // Utility Access goes by app and site; for maps the word anywhere in a title or address is enough
        {
            const auto web = [](const char* title, const char* url) {
                return GuardEngine::is_utility_target({"browser", title, ActivityTracker::extract_domain_from_url(url), url});
            };
            CHECK(web("Paris", "https://www.google.com/maps/place/Paris") && web("Maps", "https://maps.google.com/"));
            CHECK(web("Inbox", "https://mail.google.com/mail/u/0/") && web("Login", "https://netbanking.hdfcbank.com/"));
            CHECK(web("Trail Maps", "https://parks.example/") && web("Directions", "https://city.example/live?view=maps"));
            CHECK(web("Inbox (3)", "https://mail.example/") && web("Live transit times", "https://city.example/") && web("Online Banking", "https://x.example/"));
            CHECK(!web("Minecraft", "https://films.example/calendar") && !web("Cats - YouTube", "https://www.youtube.com/watch?v=a"));
            CHECK(GuardEngine::is_utility_target(GuardEngine::enrich_target({"zen.exe", "Paris - Google Maps \xE2\x80\x94 Zen Browser", "", ""})));
            CHECK(GuardEngine::is_utility_target(GuardEngine::enrich_target({"zen.exe", "Fun maps to play \xE2\x80\x94 Zen Browser", "", ""})));
            CHECK(GuardEngine::is_utility_target({"CalculatorApp.exe", "Calculator", "", ""}));
            CHECK(GuardEngine::is_utility_target({"game.exe", "World maps", "", ""}));
            CHECK(GuardEngine::is_utility_target({"com.samsung.android.calendar", "Calendar", "", "", "com.samsung.android.calendar"}));
        }

        // Whole words, so "bus" does not open every business page
        for (const char* yes : {"Bus times", "Metro map", "Next buses", "City Hospital"}) CHECK(GuardEngine::is_utility_target({"browser", yes, "a.example", "https://a.example/"}));
        CHECK(GuardEngine::is_utility_target({"browser", "Plan", "metro.example", "https://metro.example/plan"}) && GuardEngine::is_utility_target({"browser", "Plan", "a.example", "https://a.example/bus/12"}));
        for (const char* no : {"Business news", "Columbus Day", "Metropolis", "Abuse report"}) CHECK(!GuardEngine::is_utility_target({"browser", no, "a.example", "https://a.example/"}));

        // Things a strict block must not get in the way of
        {
            ActiveSession s{};
            s.active = s.running = true; s.title = "Essay"; s.strictness = Strictness::L3_Lockdown;
            const auto asks = [&](const char* app, const char* title, const char* url) {
                return GuardEngine::evaluate({app, title, "", url}, s, {}, {}, DecisionCache{}, false).needs_ai_check;
            };
            for (const char* u : {"http://localhost:3000/a", "http://127.0.0.1/", "http://192.168.1.1/login", "http://172.20.0.4:80/", "http://router/", "http://nas.local/",
                                  "http://[::1]:8080/", "https://accounts.google.com/signin", "http://captive.apple.com/hotspot-detect.html"}) CHECK(!asks("browser", "Page", u));
            for (const char* u : {"https://10.evil.com/", "https://localhost@evil.com/", "http://172.40.0.1/", "https://accounts.google.com.evil.com/", "http://8.8.8.8/"}) CHECK(asks("browser", "Page", u));

            // What the block opens itself: that page and below, not the whole site
            s.launch_target = "https://www.ocw.example/physics/";
            CHECK(!asks("browser", "Physics", "https://ocw.example/physics") && !asks("browser", "Week 2", "https://ocw.example/physics/week-2?x=1"));
            CHECK(asks("browser", "Other", "https://ocw.example/physics-memes") && asks("browser", "Other", "https://ocw.example/"));
            s.launch_target = "https://videos.example";
            CHECK(!asks("browser", "Home", "https://videos.example/") && asks("browser", "Cats", "https://videos.example/watch?v=1"));
            s.launch_target = "\"C:\\Tools\\Draw.exe\" plan.drw";
            CHECK(!asks("draw.exe", "plan", "") && asks("other.exe", "plan", ""));
            s.launch_target = "C:\\Notes\\Chapter 4.pdf";
            CHECK(!asks("Reader.exe", "Chapter 4.pdf - Reader", "") && asks("Reader.exe", "Novel.pdf - Reader", ""));
            s.launch_target = "chrome.exe";
            CHECK(asks("chrome.exe", "Cats - Google Chrome", ""));
            // A limit and an always-block rule still win over it
            CategoryRule never = make_svc("n", "Videos", 0, "", "", "^https://videos\\.example", "");
            s.launch_target = "https://videos.example";
            CHECK(GuardEngine::evaluate({"browser", "Home", "", "https://videos.example/"}, s, {never}, {}, DecisionCache{}, false).source == "quota");
        }

        // Saved verdicts: one app's window each; an appeal holds when the page's title changes; the unclear are not kept
        {
            ActiveSession s{};
            s.active = s.running = true; s.title = "Essay"; s.strictness = Strictness::L2_Focused;
            CHECK(GuardEngine::build_cache_target({"a.exe", "Settings", "", ""}) != GuardEngine::build_cache_target({"b.exe", "Settings", "", ""}));
            SqliteStore vdb;
            CHECK(vdb.open(":memory:", /*seed_if_empty=*/false));
            DecisionCache c;
            c.pin_allow("Essay", "https://v.example/w?v=1 Song", "helium", 0.94f, &vdb);
            const auto page = [&](const DecisionCache& from, const char* title, const char* url) {
                return GuardEngine::evaluate({"browser", title, "", url}, s, {}, {}, from, false).source;
            };
            CHECK(page(c, "Song (paused)", "https://v.example/w?v=1#t=9") == "helium" && page(c, "Song", "https://v.example/w?v=2") == "local-allow");
            c.put(GuardEntry{"Essay", "https://u.example/ Hm", GuardVerdict::Block, 0.5f, "decision-2", GuardEngine::kUncertainCategory, false}, &vdb);
            for (int i = 0; i < 30; ++i) c.put(GuardEntry{"Essay", "https://p.example/" + std::to_string(i) + " P", GuardVerdict::Block, 0.9f, "decision-2", "distraction", false}, &vdb);
            CHECK(page(c, "Hm", "https://u.example/") == "decision-2");
            const auto rev = c.revision();
            c.forget_uncertain();
            CHECK(c.revision() != rev && page(c, "Hm", "https://u.example/") == "local-allow" && page(c, "P", "https://p.example/3") == "decision-2");
            // After a restart with more verdicts than are loaded: the appeal and the newest are there
            DecisionCache next;
            next.load_from_store(vdb, 12);
            CHECK(next.size() == 12 && page(next, "Song", "https://v.example/w?v=1") == "helium");
            CHECK(page(next, "P", "https://p.example/29") == "decision-2" && page(next, "P", "https://p.example/0") == "local-allow");
        }

        // Apps are known by their whole name, not by part of it
        for (const char* e : {"zen.exe", "Chrome.exe", "floorp.exe", "thorium.exe", "helium.exe"}) CHECK(ActivityTracker::is_browser_exe(e));
        for (const char* e : {"kaizen.exe", "monarc.exe", "", "notchrome.exe"}) CHECK(!ActivityTracker::is_browser_exe(e));
        CHECK(GuardEngine::is_system_safe_app("dwm.exe") && GuardEngine::is_system_safe_app("Explorer.EXE"));
        {
            // Windows' own desktop is never blocked: not in Lockdown, not offline, not by a rule that always blocks it
            CategoryRule never{};
            never.id = "never"; never.name = "Never"; never.rules.exe = "dwm.exe"; never.daily_limit_sec = 0;
            ActiveSession lock{};
            lock.active = lock.running = true; lock.title = "Essay"; lock.strictness = Strictness::L3_Lockdown;
            for (const char* app : {"Bitwarden.exe", "KeePassXC.exe", "CredentialUIBroker.exe", "osk.exe", "Narrator.exe", "SnippingTool.exe", "com.x8bit.bitwarden"}) {
                CHECK(GuardEngine::evaluate({app, "Vault", "", ""}, lock, {}, {}, DecisionCache{}, false).source == "system");
            }
            CHECK(!GuardEngine::is_system_safe_app("WhatsApp.exe") && !GuardEngine::is_system_safe_app("notbitwarden.exe"));
            CHECK(GuardEngine::evaluate({"dwm.exe", "Desktop Window Manager", "", ""}, lock, {never}, {}, DecisionCache{}, false).verdict == GuardVerdict::Allow);
        }
        CHECK(!GuardEngine::is_system_safe_app("gamedwm.exe") && !GuardEngine::is_system_safe_app("iexplorer.exe"));

        // A site is guessed only from the name a title is signed with
        {
            const auto site = [](const std::string& title) { return ActivityTracker::infer_domain_from_title("chrome.exe", title + " - Google Chrome"); };
            CHECK(site("MIT 8.01 Lecture 1 - YouTube") == "youtube.com" && site("YouTube") == "youtube.com");
            CHECK(site("(3) Home / X") == "x.com" && site("sqlite.org") == "sqlite.org" && site("reddit.com/r/cpp") == "reddit.com");
            CHECK(site("Dropbox.com") == "dropbox.com" && site("linux.com") == "linux.com");
            CHECK(site("Paris \xC2\xB7 Trip | Reddit") == "reddit.com");
            for (const char* t : {"Claude Monet", "Amazon rainforest", "Why YouTube works", "Discord in the ranks", "Malcolm - X",
                                  "Is x.com down?", "v1.2 released today"}) CHECK(site(t).empty());
            CHECK(ActivityTracker::infer_domain_from_title("notepad.exe", "notes - YouTube").empty());
            CHECK(GuardEngine::enrich_target({"Code.exe", "main.cpp - VS Code", "", ""}).domain.empty());
        }

        // Each rule kind matches only its own field (the report: a terminal titled "WhatsApp backup
        // restore" counted toward a limit that only named WhatsApp.Root.exe)
        {
            CategoryRule wa = make_svc("svc_wa", "WhatsApp", 900, "WhatsApp.Root.exe", "", "", "");
            const std::vector<CategoryRule> one{wa};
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
            const std::vector<CategoryRule> two{wa};
            CHECK(GuardEngine::find_matching_service(two, {"WhatsApp.exe", "", "", ""}));
            const auto by_title = GuardEngine::find_matching_service(two, {"zen.exe", "WhatsApp — Zen Browser", "", ""});
            CHECK(by_title && by_title->match.kind == MatchKind::Title && by_title->match.text == "WhatsApp"); // browser name cleaned
            CHECK(!GuardEngine::find_matching_service(two, {"alacritty.exe", "WhatsApp backup restore", "", ""}));
            CHECK(!GuardEngine::find_matching_service(two, {"zen.exe", "whatsapp", "", ""}));
            wa.rules.title = "WhatsApp";
            const std::vector<CategoryRule> loose{wa};
            CHECK(GuardEngine::find_matching_service(loose, {"alacritty.exe", "WhatsApp backup restore", "", ""}));

            // URL rules only see real URLs (browser extension or Android), never a title or a domain guess
            CategoryRule web = make_svc("svc_web", "WhatsApp Web", 900, "", "", "^https://web\\.whatsapp\\.com/", "");
            const std::vector<CategoryRule> w1{web};
            const auto by_url = GuardEngine::find_matching_service(w1, {"browser", "WhatsApp", "", "https://web.whatsapp.com/"});
            CHECK(by_url && by_url->match.kind == MatchKind::Url && by_url->match.text == "https://web.whatsapp.com/");
            CHECK(!GuardEngine::find_matching_service(w1, {"zen.exe", "https://web.whatsapp.com/", "web.whatsapp.com", ""}));
            CHECK(!GuardEngine::find_matching_service(w1, {"browser", "WhatsApp", "", "https://WEB.whatsapp.com/"}));

            // Android: packages are searched; exe names never apply to an Android target
            CategoryRule droid = make_svc("svc_d", "WhatsApp", 900, "WhatsApp.Root.exe", "", "", "^com\\.whatsapp$");
            const std::vector<CategoryRule> droids{droid};
            GuardTarget pkg{};
            pkg.app_exe = pkg.package = "com.whatsapp";
            const auto by_pkg = GuardEngine::find_matching_service(droids, pkg);
            CHECK(by_pkg && by_pkg->match.kind == MatchKind::Package);
            pkg.app_exe = pkg.package = "com.whatsapp.w4b";
            CHECK(!GuardEngine::find_matching_service(droids, pkg));
            GuardTarget droid_exe{};
            droid_exe.app_exe = droid_exe.package = "WhatsApp.Root.exe";
            CHECK(!GuardEngine::find_matching_service(droids, droid_exe));

            // The first (newest) rule that matches decides, whichever field matched
            CategoryRule term_title = make_svc("svc_a", "Chat Words", 900, "", "Discord", "", "");
            const std::vector<CategoryRule> ranked{term_title, discord};
            const auto best = GuardEngine::find_matching_service(ranked, {"Discord.exe", "#general - Discord", "", ""});
            CHECK(best && best->service.id == "svc_a" && best->match.kind == MatchKind::Title);
            // One without a limit keeps its windows out of an older rule's limit
            CategoryRule work_chat = make_svc("svc_w", "Work chat", -1, "", "standup", "", "");
            CHECK(!GuardEngine::find_matching_service({work_chat, discord}, {"Discord.exe", "#standup - Discord", "", ""}));
            CHECK(GuardEngine::find_matching_service({work_chat, discord}, {"Discord.exe", "#general - Discord", "", ""}));

            // A service with no rules matches nothing, not even its own name
            CategoryRule bare = make_svc("svc_bare", "Discord", 900, "", "", "", "");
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

            // The block card explains a title match, the one a user may not expect
            GuardDecision by_title_dec{};
            by_title_dec.verdict = GuardVerdict::Block;
            by_title_dec.source = "quota";
            by_title_dec.quota_used_sec = by_title_dec.quota_limit_sec = 900;
            by_title_dec.service_match = RuleMatch{MatchKind::Title, "WhatsApp"};
            CHECK(GuardEngine::block_prompt(by_title_dec, "WhatsApp", idle_sess, 0, "Sound is muted.").message ==
                  "Daily limit reached. Counted by its window title (\xE2\x80\x9CWhatsApp\xE2\x80\x9D). Sound is muted.");

            // Old free-text lists become separate rules; history restores an exe's real case
            CategoryRule mig{};
            mig.name = "Mixed";
            mig.daily_limit_sec = 900;
            mig.rules = rule_match::from_service_links("whatsapp.root.exe, https://www.x.com, youtube.com/shorts, com.whatsapp, discord, steam",
                                                       {"WhatsApp.Root.exe", "Discord.exe"});
            CHECK(mig.rules.exe == "WhatsApp.Root.exe, Discord.exe");
            CHECK(mig.rules.package == "^com\\.whatsapp$");
            CHECK(mig.rules.title == "\\bsteam\\b");
            CHECK(rule_match::problem(mig.rules).message.empty());
            const std::vector<CategoryRule> migs{mig};
            CHECK(GuardEngine::find_matching_service(migs, {"browser", "Home", "", "https://x.com/home"}));
            CHECK(GuardEngine::find_matching_service(migs, {"browser", "Home", "", "https://mobile.x.com"}));
            CHECK(!GuardEngine::find_matching_service(migs, {"browser", "Home", "", "https://notx.com/"}));
            CHECK(GuardEngine::find_matching_service(migs, {"browser", "Shorts", "", "https://www.youtube.com/shorts/abc"}));
            CHECK(!GuardEngine::find_matching_service(migs, {"browser", "Video", "", "https://www.youtube.com/watch?v=1"}));
            CHECK(rule_match::from_service_links("Reddit", {}).title == "\\bReddit\\b");

            // Exclusions: a filled exclude field wins over any match, whatever its kind
            CategoryRule yt = make_svc("svc_y", "YouTube", 900, "", "YouTube", "^https://(www\\.)?youtube\\.com/", "");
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
            const CategoryRule music = make_svc("svc_m", "Music", 0, "", "Music", "", "");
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
                  "youtube.com, window title \xE2\x80\x9CYouTube\xE2\x80\x9D, except vlc.exe, window title \xE2\x80\x9CYouTube Music\xE2\x80\x9D");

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

            CHECK(rule_match::matches_summary(yt.rules) == "youtube.com, window title \xE2\x80\x9CYouTube\xE2\x80\x9D");
            CHECK(rule_match::exclusions_summary(yt.rules) == "Except vlc.exe, window title \xE2\x80\x9CYouTube Music\xE2\x80\x9D");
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
            CHECK(ActivityTracker::classify("chrome.exe", "YouTube Music", "youtube.com", "https://www.youtube.com/watch?v=4", false, {study}).category == "Uncategorized");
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
        auto d3 = judge({"notepad.exe", "notes.txt", "", ""}, idle_sess, svcs, used_under, rules, cache, false);
        CHECK(d3.verdict == GuardVerdict::Allow);
        CHECK(d3.source == "local-allow");

        // During Focused Work block -> Mindless Drift blocked, Work allowed, pinned override works
        ActiveSession foc{};
        foc.active = true;
        foc.running = true;
        foc.title = "Study Physics";
        foc.bucket = LifeBucket::Work;
        foc.strictness = Strictness::L2_Focused;

        auto d4 = judge({"chrome.exe", "Home / X", "x.com", "https://x.com"}, foc, svcs, used_under, rules, cache, false);
        CHECK(d4.verdict == GuardVerdict::Block);
        CHECK(d4.source == "tier0-drift");

        auto d5 = judge({"Code.exe", "main.cpp", "", ""}, foc, svcs, used_under, rules, cache, false);
        CHECK(d5.verdict == GuardVerdict::Allow);

        // A limited site or app is judged on its content during the block, not blocked for having a limit
        {
            CategoryRule yt = make_svc("svc_yt", "YouTube", 1800, "", "", "^https://(www\\.)?youtube\\.com", "");
            const GuardTarget lecture{"browser", "MIT 8.01 Lecture 1 - YouTube", "youtube.com", "https://www.youtube.com/watch?v=MIT801"};
            const std::vector<CategoryRule> lim{yt};
            auto open = judge(lecture, foc, lim, {{"svc_yt", 0}}, rules, cache, false);
            CHECK(open.verdict == GuardVerdict::Allow && open.needs_ai_check);
            CHECK(open.matched_service_id == "svc_yt");            // its time still counts
            CHECK(GuardEngine::allowed_within_limit(open));        // and its check-ins still come

            // The saved Tier 3 verdict decides, either way
            for (const auto v : {GuardVerdict::Allow, GuardVerdict::Block}) {
                DecisionCache saved;
                GuardEntry ge{};
                ge.context_cluster = GuardEngine::session_context_cluster(foc);
                ge.target = open.cache_target;
                ge.verdict = v;
                ge.confidence = 0.95f;
                ge.source = "decision-2";
                saved.put(ge, nullptr);
                CHECK(judge(lecture, foc, lim, {{"svc_yt", 60}}, rules, saved, false).verdict == v);
                // A used-up limit blocks whatever the content
                const auto over = judge(lecture, foc, lim, {{"svc_yt", 1800}}, rules, saved, false);
                CHECK(over.verdict == GuardVerdict::Block && over.source == "quota");
            }
            yt.daily_limit_sec = 0;
            CHECK(judge(lecture, foc, {yt}, {}, rules, cache, false).source == "quota");
            yt.daily_limit_sec = 1800;

            // Obvious drift on the limited site is blocked without asking
            const GuardTarget shorts{"browser", "cat #shorts - YouTube", "youtube.com", "https://www.youtube.com/shorts/abc"};
            const auto sh = judge(shorts, foc, lim, {}, rules, cache, false);
            CHECK(sh.verdict == GuardVerdict::Block && sh.source == "tier0-drift");

            // A failed check blocks until Gemini is reachable
            const std::unordered_set<std::string> off{DecisionCache::normalize_key(
                GuardEngine::session_context_cluster(foc), open.cache_target)};
            CHECK(judge(lecture, foc, lim, {}, rules, cache, false, &off).source == "offline");

            // A limited app filed under Work is judged too; without a limit its rule allows it
            CategoryRule chat = make_svc("svc_chat", "Chat", 1800, "Chat.exe", "", "", "");
            chat.category = "Work";
            CHECK(judge({"Chat.exe", "Study group", "", ""}, foc, {chat}, {}, rules, cache, false).needs_ai_check);
            chat.daily_limit_sec = -1;
            CHECK(!judge({"Chat.exe", "Study group", "", ""}, foc, {chat}, {}, rules, cache, false).needs_ai_check);
        }

        // Every Focused or Lockdown block keeps drift out. Pausing turns Focused off and leaves Lockdown on.
        {
            const GuardTarget feed{"chrome.exe", "Home / X", "x.com", "https://x.com"};
            for (const auto b : {LifeBucket::Work, LifeBucket::Hobby, LifeBucket::Fun}) {
                for (const auto lvl : {Strictness::L1_Gentle, Strictness::L2_Focused, Strictness::L3_Lockdown}) {
                    ActiveSession s = foc;
                    s.bucket = b;
                    s.strictness = lvl;
                    const bool guarded = lvl != Strictness::L1_Gentle;
                    CHECK((judge(feed, s, svcs, used_under, rules, cache, false).verdict == GuardVerdict::Block) == guarded);
                    s.running = false;
                    s.pause_left_sec = 60;
                    const bool still = lvl == Strictness::L3_Lockdown;
                    CHECK((judge(feed, s, svcs, used_under, rules, cache, false).verdict == GuardVerdict::Block) == still);
                    s.pause_left_sec = 0; // the pause is over and nobody resumed: blocked again
                    CHECK((judge(feed, s, svcs, used_under, rules, cache, false).verdict == GuardVerdict::Block) == guarded);
                    s.soft_ended = true; // time is up
                    CHECK(judge(feed, s, svcs, used_under, rules, cache, false).verdict == GuardVerdict::Allow);
                }
            }
            // A Hobby block is judged as a Work block is, in Focused and in Lockdown
            for (const auto lvl : {Strictness::L2_Focused, Strictness::L3_Lockdown}) {
                ActiveSession guitar = foc;
                guitar.strictness = lvl;
                guitar.bucket = LifeBucket::Hobby;
                guitar.title = "Guitar";
                const GuardTarget video{"browser", "Chords - YouTube", "youtube.com", "https://www.youtube.com/watch?v=chords"};
                const auto v = judge(video, guitar, svcs, used_under, rules, cache, false);
                CHECK(v.verdict == GuardVerdict::Allow && v.needs_ai_check); // allowed while Gemini is asked
                const std::unordered_set<std::string> off{DecisionCache::normalize_key("Guitar", v.cache_target)};
                CHECK(judge(video, guitar, svcs, used_under, rules, cache, false, &off).source == "offline");
                DecisionCache saved;
                saved.put({"Guitar", v.cache_target, GuardVerdict::Block, 0.95f, "decision-2", "distraction", false}, nullptr);
                CHECK(judge(video, guitar, svcs, used_under, rules, saved, false).verdict == GuardVerdict::Block);
                CategoryRule yt = make_svc("svc_yt", "YouTube", 1800, "", "", "youtube\\.com", "");
                const auto lim = judge(video, guitar, {yt}, {{"svc_yt", 60}}, rules, cache, false);
                CHECK(lim.verdict == GuardVerdict::Allow && GuardEngine::allowed_within_limit(lim)); // its check-ins still come
                CHECK(judge({"browser", "x #shorts - YouTube", "youtube.com", "https://www.youtube.com/shorts/a"}, guitar, {yt}, {{"svc_yt", 60}}, rules, cache, false).source == "tier0-drift");
                guitar.allowed.url = "x\\.com";
                CHECK(judge(feed, guitar, svcs, used_under, rules, cache, false).verdict == GuardVerdict::Allow); // allowed by the block
            }
            // A block's own kind of app is allowed; another kind is judged against the block
            for (const auto lvl : {Strictness::L2_Focused, Strictness::L3_Lockdown}) {
                ActiveSession art = foc;
                art.bucket = LifeBucket::Hobby;
                art.title = "Model a chair";
                art.strictness = lvl;
                CHECK(!judge({"blender.exe", "chair.blend", "", ""}, art, svcs, used_under, rules, cache, false).needs_ai_check);
                CHECK(judge({"Code.exe", "main.cpp", "", ""}, art, svcs, used_under, rules, cache, false).needs_ai_check);
                art.bucket = LifeBucket::Fun;
                art.title = "Watch a film";
                CHECK(!judge({"chrome.exe", "Netflix", "netflix.com", "https://www.netflix.com/watch/1"}, art, svcs, used_under, rules, cache, false).needs_ai_check);
                CHECK(judge({"Code.exe", "main.cpp", "", ""}, art, svcs, used_under, rules, cache, false).needs_ai_check);
            }
        }

        // System-safe app never blocked
        auto d6 = judge({"lucent.exe", "Guard - Lucent", "", ""}, foc, svcs, used_over, rules, cache, false);
        CHECK(d6.verdict == GuardVerdict::Allow);
        CHECK(d6.source == "system");

        // Coalesced UsageSpan tracker accumulates delta in RAM without per-second DB writes
        GuardEngine ge;
        const int64_t t0 = 1765800000;
        const std::optional<MatchedService> disc_app = MatchedService{discord, RuleMatch{MatchKind::Exe, "Discord.exe"}};
        CHECK(!ge.tick_usage_span(t0, "2026-12-15", "win-pc", disc_app, "Discord.exe", false, false).has_value());
        // Same-second ticks must stay in the open span instead of emitting duplicate [T, T+1] spans
        CHECK(!ge.tick_usage_span(t0, "2026-12-15", "win-pc", disc_app, "Discord.exe", false, false).has_value());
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

        // Being away is noticed after 3 minutes, which are given back, also when they are stored already
        {
            SqliteStore gdb;
            CHECK(gdb.open(":memory:", /*seed_if_empty=*/false));
            for (int i = 0; i <= 600; i += 5) CHECK(!ge.tick_usage_span(t0 + 200 + i, "2026-12-15", gdb.device_id(), disc_app, "Discord.exe", false, false));
            CHECK(gdb.add_usage_span(*ge.open_span()) && gdb.compute_used_seconds("svc_disc", "2026-12-15") == 600);
            ge.mark_span_clean();
            const auto left = ge.tick_usage_span(t0 + 801, "2026-12-15", gdb.device_id(), disc_app, "Discord.exe", true, false, 181);
            CHECK(left && left->end_epoch_s == t0 + 620 && gdb.add_usage_span(*left) && gdb.compute_used_seconds("svc_disc", "2026-12-15") == 420);
        }

        // Stored and read back with the span
        SqliteStore sdb;
        CHECK(sdb.open(":memory:", /*seed_if_empty=*/false));
        CHECK(sdb.add_usage_span(*last));
        const auto spans = sdb.list_usage_spans({"2026-12-15"});
        CHECK(spans.size() == 1 && spans[0].match_kind == "title" && spans[0].match_text == "Discord" &&
              spans[0].match_app == "alacritty.exe");
        CategoryRule stored_rules = make_svc("svc_r", "WhatsApp", 900, "WhatsApp.Root.exe", "^WhatsApp$",
                                             "^https://web\\.whatsapp\\.com/", "^com\\.whatsapp$");
        stored_rules.rules.not_exe = "WhatsApp.Beta.exe";
        stored_rules.rules.not_title = "backup";
        stored_rules.rules.not_url = "/business";
        stored_rules.rules.not_package = "w4b";
        CHECK(sdb.upsert_category_rule(stored_rules));
        const auto back = sdb.list_category_rules();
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

        // Quota meter segmentation: one segment per check-in interval, proportional remainder, single bar otherwise
        {
            const auto approx = [](float a, float b) { return std::abs(a - b) < 1e-4f; };
            // 55 / 60 min, check-in every 10 min -> 6 equal segments: 5 full + 6th half-full
            const auto disc_seg = compute_meter_segments(3300, 3600, 600);
            CHECK(disc_seg.size() == 6);
            for (int i = 0; i < 5; ++i) {
                CHECK(approx(disc_seg[i].width_frac, 1.0f / 6.0f));
                CHECK(approx(disc_seg[i].fill_frac, 1.0f));
            }
            CHECK(approx(disc_seg[5].width_frac, 1.0f / 6.0f));
            CHECK(approx(disc_seg[5].fill_frac, 0.5f));

            // 25 / 30 min, check-in every 5 min -> 6 equal segments: 5 full + 6th empty
            const auto wa_seg = compute_meter_segments(1500, 1800, 300);
            CHECK(wa_seg.size() == 6);
            CHECK(approx(wa_seg[4].fill_frac, 1.0f));
            CHECK(approx(wa_seg[5].fill_frac, 0.0f));

            // Non-divisible limit: 3 / 7 min, check-in every 5 min -> 5/7 segment (60% full) + 2/7 segment (empty)
            const auto ig_seg = compute_meter_segments(180, 420, 300);
            CHECK(ig_seg.size() == 2);
            CHECK(approx(ig_seg[0].width_frac, 5.0f / 7.0f));
            CHECK(approx(ig_seg[0].fill_frac, 0.6f));
            CHECK(approx(ig_seg[1].width_frac, 2.0f / 7.0f));
            CHECK(approx(ig_seg[1].fill_frac, 0.0f));

            // Progress into the remainder segment: 6 / 7 min, check-in every 5 min
            const auto ig_seg2 = compute_meter_segments(360, 420, 300);
            CHECK(ig_seg2.size() == 2);
            CHECK(approx(ig_seg2[0].fill_frac, 1.0f));
            CHECK(approx(ig_seg2[1].fill_frac, 0.5f));

            // No check-in -> single bar
            const auto no_ck = compute_meter_segments(600, 900, 0);
            CHECK(no_ck.size() == 1 && approx(no_ck[0].width_frac, 1.0f) && approx(no_ck[0].fill_frac, 2.0f / 3.0f));

            // Check-in >= limit -> single bar
            const auto eq_ck = compute_meter_segments(180, 300, 300);
            CHECK(eq_ck.size() == 1 && approx(eq_ck[0].fill_frac, 0.6f));

            // Always blocked (limit == 0) -> single full bar
            const auto blk = compute_meter_segments(0, 0, 300);
            CHECK(blk.size() == 1 && approx(blk[0].width_frac, 1.0f) && approx(blk[0].fill_frac, 1.0f));

            // Too many segments (> 24) -> collapses to single bar
            const auto many = compute_meter_segments(600, 3600, 60);
            CHECK(many.size() == 1 && approx(many[0].fill_frac, 1.0f / 6.0f));

            // Clamping out-of-range used values
            const auto over_u = compute_meter_segments(9000, 3600, 900);
            CHECK(over_u.size() == 4 && approx(over_u[3].fill_frac, 1.0f));
            const auto neg_u = compute_meter_segments(-50, 3600, 900);
            CHECK(neg_u.size() == 4 && approx(neg_u[0].fill_frac, 0.0f));
        }

        CategoryRule disc = make_svc("svc_disc", "Discord", 3600, "Discord.exe", "", "^https://discord\\.com/", "", 600);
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
        CategoryRule disc5 = disc;
        disc5.checkin_every_sec = 300;
        CHECK(fresh.due(disc5, 650, "2026-12-19") == 0);
        CHECK(fresh.due(disc5, 900, "2026-12-19") == 3);
        // Off: never due
        CategoryRule off = disc;
        off.id = "svc_off";
        off.checkin_every_sec = 0;
        CHECK(fresh.due(off, 0, "2026-12-19") == 0);
        CHECK(fresh.due(off, 3000, "2026-12-19") == 0);

        // Card text, shared by the desktop shield and the browser extension
        const GuardPrompt cp = GuardEngine::checkin_prompt(disc, 1200);
        CHECK(cp.checkin);
        CHECK(cp.title == "Discord");
        CHECK(cp.meta == "20 of 60 min");
        CHECK(cp.message == "40 minutes left today.");
        CHECK(cp.meter_used_sec == 1200 && cp.meter_limit_sec == 3600 && cp.meter_step_sec == 600);
        CHECK(GuardEngine::checkin_prompt(disc, 3540).message == "1 minute left today.");

        ActiveSession idle{};
        std::vector<CategoryRule> svcs{disc};
        std::vector<CategoryRule> rules = categories::default_rules();
        DecisionCache cache;
        const auto at_limit = judge({"Discord.exe", "#general - Discord", "", ""}, idle, svcs,
                                                    {{"svc_disc", 3600}}, rules, cache, false);
        CHECK(at_limit.verdict == GuardVerdict::Block);
        const GuardPrompt bp = GuardEngine::block_prompt(at_limit, "Discord", idle, 600, "Sound is muted.");
        CHECK(!bp.checkin);
        CHECK(bp.meta == "60 of 60 min");
        CHECK(bp.message == "Daily limit reached. Sound is muted.");
        CHECK(bp.meter_used_sec == 3600 && bp.meter_step_sec == 600);

        CategoryRule xg = make_svc("svc_x", "X / Twitter", 0, "", "", "^https://(www\\.)?x\\.com", "");
        const auto always = judge({"chrome.exe", "Home / X", "x.com", "https://x.com"}, idle,
                                                  {xg}, {}, rules, cache, false);
        const GuardPrompt ap = GuardEngine::block_prompt(always, "X / Twitter", idle, 0, "");
        CHECK(ap.meta.empty() && ap.meter_limit_sec == 0);
        CHECK(ap.message == "Always blocked by its limit.");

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
        CHECK(GuardEngine::block_prompt(drift, "x.com", foc, 0, "Tab is muted.").message ==
              "Mindless Drift blocked during Study Physics (Focused). Tab is muted.");

        // Blocks are recorded once each, not every few seconds
        BlockLog blog;
        CHECK(blog.is_new("a", 100) && !blog.is_new("a", 105) && !blog.is_new("a", 160) && blog.is_new("b", 160));
        CHECK(blog.is_new("a", 300));
        SqliteStore bdb;
        CHECK(bdb.open(":memory:", /*seed_if_empty=*/false));
        CHECK(bdb.add_block_record({0, "2026-12-26", 100, "browser", "x.com", "Home / X", "tier0-drift", "Drift", "Essay"}));
        CHECK(bdb.add_block_record({0, "2026-12-27", 200, "Discord.exe", "Discord", "#general", "quota", "Limit", ""}));
        CHECK(bdb.list_block_records({}).size() == 2 && bdb.list_block_records({}).front().target == "Discord");
        const auto on_day = bdb.list_block_records({"2026-12-26"});
        CHECK(on_day.size() == 1 && on_day[0].reason == "Drift" && on_day[0].context == "Essay" && on_day[0].title == "Home / X");
        CHECK(bdb.list_block_records({}, 1).size() == 1);
        CHECK(bdb.clear_all_user_data() && bdb.list_block_records({}).empty());

        // Stored with the limit; an old database gains the column with check-ins off
        SqliteStore cdb;
        CHECK(cdb.open(":memory:", /*seed_if_empty=*/false));
        CHECK(cdb.upsert_category_rule(disc));
        auto stored = cdb.list_category_rules();
        CHECK(stored.size() == 1 && stored[0].checkin_every_sec == 600);
        disc.checkin_every_sec = 0;
        CHECK(cdb.upsert_category_rule(disc));
        CHECK(cdb.list_category_rules()[0].checkin_every_sec == 0);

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
            auto olds = old_db.list_category_rules();
            CHECK(olds.size() == 1 && olds[0].name == "Reddit" && olds[0].daily_limit_sec == 900 && olds[0].checkin_every_sec == 0);
            CHECK(olds[0].category == "Mindless Drift"); // where the starting rules put reddit.com
            // Its old links list became a URL rule, and the old column is gone
            CHECK(olds[0].rules == (MatchRules{"", "", "^https?://([^/?#]*\\.)?reddit\\.com([/:?#]|$)", "", "", "", "", ""}));
            CHECK(old_db.upsert_category_rule(olds[0]));
        }
        {
            sqlite3_stmt* st = nullptr;
            CHECK(sqlite3_prepare_v2(raw, "SELECT id FROM service_groups;", -1, &st, nullptr) != SQLITE_OK);
            sqlite3_finalize(st);
            SqliteStore again;
            CHECK(again.open(uri, /*seed_if_empty=*/false));
            CHECK(again.list_category_rules().at(0).rules.url == "^https?://([^/?#]*\\.)?reddit\\.com([/:?#]|$)");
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

            // Key counts from when only 30 keys were counted stay theirs; the others start at zero and are kept
            CHECK(sqlite3_exec(raw, "UPDATE telemetry_state SET key_heat_csv='7,0,9,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,140';",
                               nullptr, nullptr, nullptr) == SQLITE_OK);
            auto keys = old_db.load_telemetry("2026-12-21");
            CHECK(keys.key_heat[0] == 7 && keys.key_heat[2] == 9 && keys.key_heat[29] == 140 && keys.key_heat[30] == 0 && keys.key_heat.back() == 0);
            keys.key_heat.back() = 5;
            CHECK(old_db.save_telemetry(keys));
            CHECK(old_db.load_telemetry("2026-12-21").key_heat == keys.key_heat);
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
        CHECK(rdb.allow_for_task("t_rep", {"Code.exe", "main.cpp", "", ""}));
        CHECK(rdb.allow_for_task("t_rep", {"blender.exe", "sim.blend", "", ""}));
        auto loaded = rdb.get_task("t_rep");
        CHECK(loaded.has_value());
        CHECK(loaded->repeat == rep.repeat);
        CHECK(loaded->allowed.exe == "Code.exe, blender.exe" && loaded->allowed.not_title == "Settings");
        CHECK(!rdb.allow_for_task("t_missing", {"blender.exe", "", "", ""}) && !rdb.allow_for_task("", {"blender.exe", "", "", ""}));

        // Starting and completing a repeating task marks last_completed_day without permanently retiring it
        SchedulerEngine rsched(rdb);
        CHECK(rsched.start_task("t_rep", false, ref_now));
        CHECK(rsched.session().allowed == loaded->allowed);
        CHECK(rsched.session().context_cluster == "Study Physics");

        // Per-block whitelist overrides service quotas & drift at Tier 0
        CategoryRule bl_svc = make_svc("svc_bl", "Blender", 0, "blender.exe", "", "", "");
        std::vector<CategoryRule> rsvcs{bl_svc};
        std::vector<CategoryRule> rrules = categories::default_rules();
        std::erase_if(rrules, [](const CategoryRule& r) { return r.id == "def_05_research"; }); // no rule covers Wikipedia here
        DecisionCache rcache;
        std::unordered_map<std::string, int64_t> rused;

        auto dwl = judge({"blender.exe", "physics_sim.blend", "", ""}, rsched.session(), rsvcs, rused, rrules, rcache, false);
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
        page1_pin.source = "helium";
        page1_pin.pinned = true;
        rcache.put(page1_pin, &rdb);

        auto dp1 = judge(page1, rsched.session(), rsvcs, rused, rrules, rcache, false);
        CHECK(dp1.verdict == GuardVerdict::Allow);
        CHECK(dp1.source == "helium");
        CHECK(!dp1.needs_ai_check);

        // New URL/page/title on the same website misses page1's cache and requests Tier 3 -> Tier 4
        auto dp2 = judge(page2, rsched.session(), rsvcs, rused, rrules, rcache, false);
        CHECK(dp2.source == "local-allow");
        CHECK(dp2.needs_ai_check);
        CHECK(dp2.cache_target == GuardEngine::build_cache_target(GuardEngine::enrich_target(page2)));

        // Tier 3 check failed (offline): page2 blocks from the in-memory set only, and keeps retrying
        const std::string rctx = GuardEngine::session_context_cluster(rsched.session());
        std::unordered_set<std::string> offline{DecisionCache::normalize_key(rctx, dp2.cache_target)};
        auto dp2_off = judge(page2, rsched.session(), rsvcs, rused, rrules, rcache, false, &offline);
        CHECK(dp2_off.verdict == GuardVerdict::Block);
        CHECK(dp2_off.source == "offline");
        CHECK(dp2_off.needs_ai_check);
        CHECK(dp2_off.reason.find("Offline") == 0);
        CHECK(!rcache.lookup(rctx, dp2.cache_target).has_value()); // never cached
        // Other targets and pinned pages are unaffected by page2's offline block
        CHECK(judge(page1, rsched.session(), rsvcs, rused, rrules, rcache, false, &offline).verdict == GuardVerdict::Allow);
        // Once the set is cleared (check succeeded), page2 is back to allow-while-checking
        offline.clear();
        CHECK(judge(page2, rsched.session(), rsvcs, rused, rrules, rcache, false, &offline).source == "local-allow");

        // Offline blocks only apply during Focused/Lockdown Work blocks
        ActiveSession idle_rs{};
        std::unordered_set<std::string> offline_idle{DecisionCache::normalize_key(
            GuardEngine::session_context_cluster(idle_rs), GuardEngine::build_cache_target(page2))};
        CHECK(judge(page2, idle_rs, rsvcs, rused, rrules, rcache, false, &offline_idle).verdict == GuardVerdict::Allow);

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
        auto d_unc = judge(amb_app, rsched.session(), rsvcs, rused, rrules, ucache, false);
        CHECK(d_unc.verdict == GuardVerdict::Block);
        CHECK(d_unc.source == "decision-2");
        CHECK(!d_unc.needs_ai_check);
        CHECK(d_unc.reason == "Unclear if this is on task (55%)");
        // ...and an approved Tier 4 appeal pin on the same key lifts it
        GuardEntry amb_pin = amb_entry;
        amb_pin.verdict = GuardVerdict::Allow;
        amb_pin.confidence = 0.94f;
        amb_pin.source = "helium";
        amb_pin.category = "on_task_override";
        amb_pin.pinned = true;
        ucache.put(amb_pin, nullptr);
        CHECK(judge(amb_app, rsched.session(), rsvcs, rused, rrules, ucache, false).verdict == GuardVerdict::Allow);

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
        auto d_thermo_win = judge(thermo_win, rsched.session(), rsvcs, rused, rrules, rcache, false);
        auto d_thermo_tab = judge(thermo_tab, rsched.session(), rsvcs, rused, rrules, rcache, false);
        CHECK(!d_thermo_win.cache_target.empty());
        CHECK(d_thermo_win.cache_target == d_thermo_tab.cache_target);
        // A site no rule covers is not auto-allowed during a focus block: each article gets a relevance check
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
        CHECK(judge(thermo_tab, rsched.session(), rsvcs, rused, rrules, wcache, false).verdict == GuardVerdict::Allow);
        CHECK(judge(thermo_win, rsched.session(), rsvcs, rused, rrules, wcache, false).verdict == GuardVerdict::Allow);
        CHECK(judge(game_tab, rsched.session(), rsvcs, rused, rrules, wcache, false).verdict == GuardVerdict::Block);

        // A Work rule the user made allows a whole site locally
        std::vector<CategoryRule> wiki_rule{CategoryRule{"r_wiki", MatchRules{"", "", "^https://en\\.wikipedia\\.org/", "", "", "", "", ""}, "Work", LifeBucket::Work, 10}};
        auto d_wiki_rule = judge(game_tab, rsched.session(), rsvcs, rused, wiki_rule, rcache, false);
        CHECK(d_wiki_rule.verdict == GuardVerdict::Allow);
        CHECK(!d_wiki_rule.needs_ai_check);
        // ...and so does a starting one
        CHECK(!judge(game_tab, rsched.session(), rsvcs, rused, categories::default_rules(), rcache, false).needs_ai_check);

        // A browser in the block's allowed apps does not whitelist every page...
        ActiveSession zen_sess = rsched.session();
        zen_sess.allowed = MatchRules{"zen.exe, Code.exe", "", "", "", "", "", "", ""};
        auto d_zen = judge(game_tab, zen_sess, rsvcs, rused, rrules, wcache, false);
        CHECK(d_zen.source != "task-whitelist");
        CHECK(d_zen.verdict == GuardVerdict::Block);
        CHECK(judge(thermo_win, zen_sess, rsvcs, rused, rrules, rcache, false).source != "task-whitelist");
        // ...while desktop apps and explicit sites in the list still are
        CHECK(judge({"Code.exe", "main.cpp", "", ""}, zen_sess, rsvcs, rused, rrules, rcache, false).source == "task-whitelist");
        zen_sess.allowed = MatchRules{"", "", "^https://en\\.wikipedia\\.org/", "", "", "", "", ""};
        CHECK(judge(game_tab, zen_sess, rsvcs, rused, rrules, wcache, false).source == "task-whitelist");
        // An excluded page is not allowed by the list, so it is judged like any other
        zen_sess.allowed.not_title = "Operative";
        CHECK(judge(game_tab, zen_sess, rsvcs, rused, rrules, wcache, false).verdict == GuardVerdict::Block);
        CHECK(judge(thermo_tab, zen_sess, rsvcs, rused, rrules, rcache, false).source == "task-whitelist");
        // With an exclusion, a whole browser may be allowed
        zen_sess.allowed = MatchRules{"zen.exe", "", "", "", "", "Operative", "", ""};
        CHECK(judge(thermo_win, zen_sess, rsvcs, rused, rrules, rcache, false).source == "task-whitelist");

        // Browser UI pages (no URL) are allowed without a Tier 3 check
        auto d_addons = judge({"zen.exe", "Add-ons Manager \xE2\x80\x94 Zen Browser", "", ""},
                                              rsched.session(), rsvcs, rused, rrules, rcache, false);
        CHECK(d_addons.verdict == GuardVerdict::Allow);
        CHECK(!d_addons.needs_ai_check);
        CHECK(judge({"zen.exe", "Zen Browser", "", ""}, rsched.session(), rsvcs, rused, rrules, rcache, false).verdict == GuardVerdict::Allow);

        // An empty target is never checked or matched against the cache
        DecisionCache ecache;
        ecache.put(GuardEntry{rctx, "", GuardVerdict::Block, 0.5f, "decision-2", "uncertain", false}, nullptr);
        auto d_empty = judge({"", "", "", ""}, rsched.session(), rsvcs, rused, rrules, ecache, false);
        CHECK(d_empty.verdict == GuardVerdict::Allow);
        CHECK(!d_empty.needs_ai_check);

        // Tier 3 is asked about the page's topic, not its site
        const std::string topic_req = GeminiClient::build_guard_decision_request(
            "Study Physics", "", "", thermo_url, "Thermodynamics - Wikipedia");
        CHECK(topic_req.find("not the site it is on") != std::string::npos);

        // If YouTube also has a daily limit, page1 stays allowed (pinned) and page2 still goes to Tier 3
        CategoryRule yt_svc = make_svc("svc_yt", "YouTube", 900, "", "", "^https://(www\\.)?youtube\\.com/", "");
        std::vector<CategoryRule> rsvcs_yt{bl_svc, yt_svc};
        CHECK(judge(page1, rsched.session(), rsvcs_yt, rused, rrules, rcache, false).verdict == GuardVerdict::Allow);
        CHECK(judge(page2, rsched.session(), rsvcs_yt, rused, rrules, rcache, false).needs_ai_check);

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
        auto dp1_next = judge(page1, rsched.session(), rsvcs, rused, rrules, fresh_cache, false);
        CHECK(dp1_next.verdict == GuardVerdict::Allow);
        CHECK(!dp1_next.needs_ai_check);
        auto dp2_next = judge(page2, rsched.session(), rsvcs, rused, rrules, fresh_cache, false);
        CHECK(dp2_next.needs_ai_check);
    }

    // Built-in sites match by host: "x.com" is not inside netflix.com or dropbox.com
    {
        const auto defaults = categories::default_rules();
        const auto cat = [&](const std::string& d) {
            return ActivityTracker::classify("browser", "Page", d, "https://" + d + "/", false, defaults).category;
        };
        for (const char* d : {"x.com", "mobile.x.com", "old.reddit.com", "tiktok.com"}) CHECK(cat(d) == "Mindless Drift");
        for (const char* d : {"dropbox.com", "fedex.com", "xbox.com", "wix.com", "notreddit.com"}) CHECK(cat(d) == "Uncategorized");
        CHECK(cat("netflix.com") == "Fun");
        CHECK(cat("m.youtube.com") == "Fun");
        CHECK(cat("en.wikipedia.org") == "Work");

        // On the phone the same rules name its apps, by exact package
        const auto phone = categories::default_rules({}, /*android=*/true);
        CHECK(phone.size() == defaults.size());
        for (const auto& r : phone) CHECK(r.rules.exe.empty() && rule_match::problem(r.rules).message.empty());
        const auto app = [&](const std::string& pkg, const std::string& url = "") {
            return ActivityTracker::classify(pkg, "App", "", url, false, phone).category;
        };
        for (const char* p : {"com.zhiliaoapp.musically", "com.instagram.android", "com.reddit.frontpage", "com.twitter.android"}) CHECK(app(p) == "Mindless Drift");
        CHECK(app("com.google.android.youtube") == "Fun" && app("com.google.android.youtube", "https://www.youtube.com/shorts") == "Mindless Drift");
        CHECK(app("com.ichi2.anki") == "Work" && app("com.whatsapp") == "Communication" && app("com.example.whatsapp") == "Uncategorized");
    }

    // Patterns in plain words, for every list; one with no plain form is shown as written
    {
        const auto plain = [](MatchRules r) { return rule_match::rules_summary(r); };
        const auto url = [&](const std::string& p) { return plain(MatchRules{"", "", p, "", "", "", "", ""}); };
        const auto pkg = [&](const std::string& p) { return plain(MatchRules{"", "", "", p, "", "", "", ""}); };
        const auto title = [&](const std::string& p) { return plain(MatchRules{"", p, "", "", "", "", "", ""}); };
        CHECK(url(rule_match::site_pattern("ocw.mit.edu")) == "ocw.mit.edu");
        CHECK(url(rule_match::site_pattern("youtube.com/shorts")) == "youtube.com/shorts");
        CHECK(url(rule_match::sites_pattern({"x.com", "youtube.com/shorts"})) == "x.com, youtube.com/shorts");
        CHECK(url("(?:" + rule_match::site_pattern("x.com") + ")|(?:" + rule_match::site_pattern("reddit.com") + ")") == "x.com, reddit.com");
        CHECK(url("^https://(www\\.|m\\.)?(youtube\\.com/shorts|tiktok\\.com)") == "youtube.com/shorts, tiktok.com");
        CHECK(url("^https://(www\\.)?(x|instagram)\\.com/") == "x.com, instagram.com");
        CHECK(url("^https?://[^/?#]*discord") == "URL \xE2\x80\x9C""discord\xE2\x80\x9D");
        CHECK(url("/direct/") == "URL \xE2\x80\x9C/direct/\xE2\x80\x9D");
        CHECK(url("watch\\?v=[a-z]+") == "URL watch\\?v=[a-z]+");
        CHECK(pkg("^com\\.(twitter\\.android|instagram\\.android)$") == "com.twitter.android, com.instagram.android");
        CHECK(pkg("^com\\.google") == "com.google\xE2\x80\xA6");
        CHECK(pkg("^com\\..*game") == "Package ^com\\..*game");
        CHECK(title("[Hh]acker [Nn]ews") == "Window title \xE2\x80\x9Chacker news\xE2\x80\x9D");
        CHECK(title("(") == "Window title (");
        CHECK(plain(MatchRules{"Discord.exe", "", rule_match::site_pattern("discord.com"), "^com\\.discord$", "", "", "", ""}) ==
              "discord.com, Discord.exe, com.discord");
        CHECK(rule_match::describe(MatchKind::Url, "chrome.exe", "https://www.youtube.com/shorts") == "youtube.com/shorts");
        CHECK(rule_match::describe(MatchKind::Url, "chrome.exe", "https://x.com/") == "x.com");
    }

    // The Categories page: rules every install starts with, names, search, filters and time per rule
    {
        SqliteStore cdb;
        CHECK(cdb.open(":memory:", /*seed_if_empty=*/false));
        CHECK(cdb.list_category_rules().empty());
        CHECK(cdb.insert_activity_events_bulk({ActivityEvent{0, "2026-12-01", 100, 200, "gimp-2.10.exe", "a.xcf", "", "", "", LifeBucket::Work, false},
                                               ActivityEvent{0, "2026-12-01", 200, 300, "code.exe", "a.cpp", "", "", "", LifeBucket::Work, false}}) == 2);
        CHECK(cdb.add_default_category_rules());
        CHECK(!cdb.add_default_category_rules()); // once
        auto rules = cdb.list_category_rules();
        CHECK(rules.size() == 11);
        for (const auto& r : rules) {
            CHECK(!r.has_limit() && !r.name.empty());
            CHECK(rule_match::problem(r.rules).message.empty());
            CHECK(rule_match::rules_summary(r.rules).find('\\') == std::string::npos); // every one reads in plain words
        }
        // Recorded apps keep their own case, and versioned names are found
        CHECK(ActivityTracker::classify("code.exe", "", "", "", false, rules).category == "Work");
        CHECK(ActivityTracker::classify("gimp-2.10.exe", "", "", "", false, rules).category == "Hobby");
        CHECK(ActivityTracker::classify("chrome.exe", "Short", "youtube.com", "https://www.youtube.com/shorts/abc", false, rules).category == "Mindless Drift");

        // A newer rule wins, and gets a name when it has none
        CategoryRule mine{"cr_yt", MatchRules{"", "", rule_match::site_pattern("youtube.com"), "", "", "", "", ""}, "Study", LifeBucket::Work};
        CHECK(cdb.upsert_category_rule(mine));
        rules = cdb.list_category_rules();
        CHECK(rules.front().id == "cr_yt" && rules.front().name == "youtube.com");
        const auto mine_cls = ActivityTracker::classify("chrome.exe", "Short", "youtube.com", "https://www.youtube.com/shorts/abc", false, rules);
        CHECK(mine_cls.category == "Study");

        // Editing keeps a rule's place; a deleted starting rule stays deleted until all data is cleared
        auto social = *std::find_if(rules.begin(), rules.end(), [](const CategoryRule& r) { return r.name == "Social feeds"; });
        const int social_place = social.priority;
        social.name = "Feeds";
        social.priority = CategoryRule::kNewest;
        social.daily_limit_sec = 1800;
        social.checkin_every_sec = 300;
        CHECK(cdb.upsert_category_rule(social));
        CHECK(cdb.delete_category_rule("def_09_games"));
        CHECK(!cdb.add_default_category_rules());
        cdb.save_settings(cdb.load_settings());
        CHECK(!cdb.add_default_category_rules());
        rules = cdb.list_category_rules();
        CHECK(rules.size() == 11);
        for (const auto& r : rules) {
            if (r.id == social.id) CHECK(r.priority == social_place && r.daily_limit_sec == 1800 && r.checkin_every_sec == 300);
        }

        const std::vector<ActivityEvent> week{
            ActivityEvent{1, "d", 0, 600, "chrome.exe", "Home / X", "x.com", "https://x.com/home", "", LifeBucket::Work, false},
            ActivityEvent{2, "d", 600, 1500, "chrome.exe", "Lecture", "youtube.com", "https://www.youtube.com/watch?v=1", "", LifeBucket::Work, false},
            ActivityEvent{3, "d", 1500, 1800, "chrome.exe", "Tasks", "ticktick.com", "https://ticktick.com/", "", LifeBucket::Work, false},
            ActivityEvent{4, "d", 1800, 1830, "KiCad.exe", "pcb", "", "", "", LifeBucket::Work, false},
            ActivityEvent{5, "d", 1830, 2030, "chrome.exe", "Private window", "", "", "", LifeBucket::Work, false},
            ActivityEvent{6, "d", 2030, 2330, "explorer.exe", "Files", "", "", "", LifeBucket::Work, false},
            ActivityEvent{7, "d", 2330, 2630, "com.android.launcher3", "Home", "", "", "", LifeBucket::Work, false},
            ActivityEvent{8, "d", 2630, 2930, "AFK", "", "", "", "", LifeBucket::Rest, true}};
        ActivityEvent live{4, "d", 1800, 1890, "KiCad.exe", "pcb", "", "", "", LifeBucket::Work, false}; // stored earlier, still open
        const auto use = categories::usage(week, &live, rules, {"com.android.launcher3"});
        CHECK(use.seconds_by_rule.at("cr_yt") == 900 && use.seconds_by_rule.at(social.id) == 600);
        CHECK(use.uncategorized.size() == 2);
        CHECK(use.uncategorized[0].label == "ticktick.com" && use.uncategorized[0].is_site && use.uncategorized[0].seconds == 300);
        CHECK(use.uncategorized[1].label == "KiCad.exe" && !use.uncategorized[1].is_site && use.uncategorized[1].seconds == 90);

        const auto all = categories::view(rules, use, {});
        CHECK(all.rows.size() == 11 && all.counts[0] == 11);
        CHECK(all.counts[1] + all.counts[2] + all.counts[3] + all.counts[4] == all.counts[0]);
        CHECK(all.rows[0].rule.id == "cr_yt" && all.rows[1].rule.id == social.id && all.rows[1].seconds == 600);
        CHECK(all.uncategorized_seconds == 390);
        const auto ask = [&](const char* text) { categories::Query q; q.text = text; return categories::view(rules, use, q); };
        const auto found = ask(" ReDDit ");
        CHECK(found.rows.size() == 1 && found.rows[0].rule.name == "Feeds" && found.uncategorized.empty());
        CHECK(ask("tick").uncategorized.size() == 1);
        // An address finds the rules that cover it
        CHECK(ask("reddit.com/r/books").rows.size() == 1 && ask("https://old.reddit.com/r/Books").rows[0].rule.id == social.id);
        CHECK(ask("example.com/a").rows.empty());
        CHECK(ask("Reddit.com/r/Books").rows.size() == 1 && ask("HTTPS://WWW.Reddit.com").rows.size() == 1);
        categories::Query only{};
        only.bucket = 3;
        const auto drift = categories::view(rules, use, only);
        CHECK(drift.rows.size() == 2 && drift.counts[0] == 11 && drift.limited == 1 && drift.uncategorized.empty());
        only = {};
        only.limited = true;
        const auto limited = categories::view(rules, use, only);
        CHECK(limited.rows.size() == 1 && limited.rows[0].rule.id == social.id && limited.counts[0] == 1 && limited.counts[4] == 1);
        CHECK(limited.limited == 1 && all.limited == 1 && limited.uncategorized.empty());
        // Sorting: by name or category either way, equal ones still by time
        const auto sorted = [&](categories::Sort by, bool down) {
            categories::Query q;
            q.sort = by;
            q.descending = down;
            return categories::view(rules, use, q).rows;
        };
        CHECK(sorted(categories::Sort::Usage, false).back().rule.id == "cr_yt");
        const auto names = sorted(categories::Sort::Name, false);
        CHECK(names.front().rule.name == "3D, art and design" && names.back().rule.name == "youtube.com");
        CHECK(sorted(categories::Sort::Name, true).front().rule.name == "youtube.com");
        const auto cats = sorted(categories::Sort::Category, false);
        CHECK(cats.back().rule.category == "Mindless Drift" && cats[cats.size() - 2].rule.id == social.id);
        CHECK(sorted(categories::Sort::Category, true).front().rule.id == social.id);

        // The line about the last window
        const GuardTarget feed{"browser", "Home", "reddit.com", "https://www.reddit.com/"};
        CHECK(categories::coverage(rules, feed, {{social.id, 200}}) == "counts toward Feeds, 3 of 30 min today");
        CHECK(categories::coverage(rules, {"code.exe", "main.cpp", "", ""}, {}) == "is covered by Coding tools");
        CHECK(categories::coverage(rules, {"KiCad.exe", "pcb", "", ""}, {}) == "is not covered by a rule");

        const CategoryRule quick = categories::rule_for_activity("KiCad.exe", false, 1);
        CHECK(quick.name == "KiCad" && quick.rules.exe == "KiCad.exe" && quick.category == "Hobby" && quick.bucket == LifeBucket::Hobby);
        CHECK(categories::rule_for_activity("ticktick.com", true, 3).category == "Mindless Drift");

        CHECK(cdb.clear_all_user_data());
        CHECK(cdb.add_default_category_rules() && cdb.list_category_rules().size() == 11);
    }

    // Limits kept in a list of their own become part of the category rules, with their recorded use
    {
        const char* uri = "file:lucent_limit_merge?mode=memory&cache=shared";
        sqlite3* raw = nullptr;
        CHECK(sqlite3_open_v2(uri, &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_URI, nullptr) == SQLITE_OK);
        SqliteStore old;
        CHECK(old.open(uri, false));
        CategoryRule chat{"cr_chat", MatchRules{"Discord.exe", "", "", "", "", "", "", ""}, "Mindless Drift", LifeBucket::Fun, 50};
        CategoryRule mail{"cr_mail", MatchRules{"", "", rule_match::site_pattern("web.whatsapp.com"), "", "", "", "", ""}, "Communication", LifeBucket::Work, 50};
        CHECK(old.upsert_category_rule(chat) && old.upsert_category_rule(mail));
        old.close();
        const std::string cols = "id, name, daily_limit_sec, checkin_every_sec, match_exe, match_title, match_url, match_package, except_exe, except_title, except_url, except_package";
        const auto row = [](const std::string& id, const std::string& name, int limit, int every, const std::string& exe, const std::string& url) {
            return "('" + id + "', '" + name + "', " + std::to_string(limit) + ", " + std::to_string(every) + ", '" + exe + "', '', '" + url + "', '', '', '', '', '')";
        };
        const std::string sql =
            "CREATE TABLE usage_spans (span_id TEXT PRIMARY KEY, service_id TEXT NOT NULL, device_id TEXT NOT NULL, day_bucket TEXT NOT NULL, "
            "start_epoch_s INTEGER NOT NULL, end_epoch_s INTEGER NOT NULL, contextual_exempt INTEGER NOT NULL DEFAULT 0);"
            "INSERT INTO usage_spans VALUES ('sp1', 'svc_d', 'pc', '2026-12-22', 1000, 1600, 0), ('sp2', 'svc_x', 'pc', '2026-12-22', 2000, 2300, 0);"
            "CREATE TABLE service_groups (id TEXT PRIMARY KEY, name TEXT NOT NULL, daily_limit_sec INTEGER, checkin_every_sec INTEGER, match_exe TEXT, "
            "match_title TEXT, match_url TEXT, match_package TEXT, except_exe TEXT, except_title TEXT, except_url TEXT, except_package TEXT);"
            "INSERT INTO service_groups (" + cols + ") VALUES " + row("svc_d", "Discord", 3600, 600, "Discord.exe", "") + ", " +
            row("svc_x", "X", 900, 300, "", rule_match::site_pattern("x.com")) + ", " +
            row("svc_y", "YouTube", 3600, 900, "", "^https?://((www\\.|m\\.)?youtube\\.com|youtu\\.be)([/?#]|$)") + ", " +
            row("svc_w", "WhatsApp", 0, 0, "WhatsApp.Root.exe", rule_match::site_pattern("web.whatsapp.com")) + ", " +
            row("svc_z", "Odd", 60, 0, "odd.exe", "") + ", " + row("svc_e", "Empty", 60, 0, "", "") + ";";
        CHECK(sqlite3_exec(raw, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK);
        for (int pass = 0; pass < 2; ++pass) { // reopening changes nothing
            SqliteStore db2;
            CHECK(db2.open(uri, false));
            const auto merged = db2.list_category_rules();
            CHECK(merged.size() == 6); // two rules, one of them with a limit now, and four new ones
            const auto get = [&](const std::string& id) {
                for (const auto& r : merged) if (r.id == id) return r;
                return CategoryRule{};
            };
            const CategoryRule d = get("cr_chat");
            CHECK(d.name == "Discord" && d.daily_limit_sec == 3600 && d.checkin_every_sec == 600 && d.category == "Mindless Drift");
            // In memory the activity files last as long as their store
            if (pass == 0) CHECK(db2.compute_used_seconds("cr_chat", "2026-12-22") == 600 && db2.compute_used_seconds("svc_x", "2026-12-22") == 300);
            CHECK(get("svc_x").category == "Mindless Drift" && get("svc_x").daily_limit_sec == 900);
            CHECK(get("svc_y").category == "Fun" && get("svc_y").bucket == LifeBucket::Fun && get("svc_y").checkin_every_sec == 900);
            CHECK(get("svc_w").category == "Communication" && get("svc_w").daily_limit_sec == 0); // by the existing rule for its site
            CHECK(get("svc_z").category == "Mindless Drift");
            CHECK(!get("cr_mail").has_limit());
            // Limits still come first, so a site they share with an older rule counts
            CHECK(GuardEngine::find_matching_service(merged, {"browser", "", "", "https://web.whatsapp.com/"})->service.id == "svc_w");
            CHECK(sqlite3_exec(raw, "SELECT id FROM service_groups;", nullptr, nullptr, nullptr) != SQLITE_OK);
        }
        sqlite3_close(raw);
    }

    // Personal Shelves: four lists to start with, then the user's own
    {
        const char* uri = "file:lucent_shelves?mode=memory&cache=shared";
        sqlite3* raw = nullptr;
        CHECK(sqlite3_open_v2(uri, &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_URI, nullptr) == SQLITE_OK);
        // A database from when the four were fixed keeps its items
        CHECK(sqlite3_exec(raw, "CREATE TABLE shelf_items (id TEXT PRIMARY KEY, shelf_kind INTEGER NOT NULL DEFAULT 0, title TEXT NOT NULL, "
            "est_minutes INTEGER NOT NULL DEFAULT 25, energy_level TEXT NOT NULL DEFAULT 'Med', progress_cursor TEXT NOT NULL DEFAULT '', "
            "launch_target TEXT NOT NULL DEFAULT '', tiny_action TEXT NOT NULL DEFAULT '', completed INTEGER NOT NULL DEFAULT 0);"
            "INSERT INTO shelf_items (id, shelf_kind, title) VALUES ('a', 1, 'Show'), ('b', 3, 'Guitar'), ('c', 0, 'Backups');", nullptr, nullptr, nullptr) == SQLITE_OK);
        SqliteStore sdb;
        CHECK(sdb.open(uri, /*seed_if_empty=*/false));
        auto lists = sdb.list_shelves();
        CHECK(lists.size() == 4 && lists[0].name == "Pending" && lists[1].name == "To-Watch" && lists[2].name == "To-Play" && lists[3].name == "Hobbies");
        auto items = sdb.list_shelf_items();
        CHECK(items.size() == 3 && items[0].id == "c" && items[0].bucket == LifeBucket::Work);
        CHECK(items[1].id == "a" && items[1].bucket == LifeBucket::Fun && items[2].id == "b" && items[2].bucket == LifeBucket::Hobby);

        // Added last, renamed in place, and time on its items follows its bucket
        const int books = sdb.upsert_shelf(Shelf{-1, "To-Read", LifeBucket::Hobby});
        CHECK(books > 3 && sdb.list_shelves().back().id == books);
        ShelfItem novel{};
        novel.id = "d"; novel.shelf = books; novel.title = "Novel";
        CHECK(sdb.upsert_shelf_item(novel));
        CHECK(sdb.upsert_shelf(Shelf{1, "Shows", LifeBucket::Fun}) == 1);
        lists = sdb.list_shelves();
        CHECK(lists.size() == 5 && lists[1].name == "Shows");
        CHECK(sdb.list_shelf_items().back().title == "Novel" && sdb.list_shelf_items().back().bucket == LifeBucket::Hobby);
        CHECK(sdb.upsert_shelf(Shelf{-1, "", LifeBucket::Fun}) == -1);
        CHECK(!SqliteStore::shelf_name_problem(lists, -1, "  ").empty());
        CHECK(!SqliteStore::shelf_name_problem(lists, -1, "to-read ").empty());
        CHECK(SqliteStore::shelf_name_problem(lists, books, "To-Read").empty()); // its own name

        // Deleting takes its items too, and stays deleted after a restart; undo puts everything back in place
        const Shelf shows = lists[1];
        const ShelfItem show = sdb.list_shelf_items()[1];
        CHECK(show.id == "a" && sdb.delete_shelf(1));
        CHECK(sdb.list_shelves().size() == 4 && sdb.list_shelf_items().size() == 3);
        sdb.close();
        CHECK(sdb.open(uri, false) && sdb.list_shelves().size() == 4);
        CHECK(sdb.upsert_shelf(shows) == 1 && sdb.upsert_shelf_item(show));
        CHECK(sdb.list_shelves()[1].name == "Shows" && sdb.list_shelf_items()[1].id == "a");
        // All of them can go; an id is never used again
        for (const Shelf& s : sdb.list_shelves()) CHECK(sdb.delete_shelf(s.id));
        CHECK(sdb.list_shelves().empty() && sdb.list_shelf_items().empty());
        CHECK(sdb.upsert_shelf(Shelf{-1, "New", LifeBucket::Work}) > books);
        CHECK(sdb.clear_all_user_data() && sdb.list_shelves().size() == 4 && sdb.list_shelves()[0].name == "Pending");
        sdb.close();
        sqlite3_close(raw);
    }

    // Activity files: one per device and month beside the database, with totals that always match them
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / ("lucent_test_" + std::to_string(std::random_device{}()));
        struct Cleanup { fs::path p; ~Cleanup() { std::error_code ec; fs::remove_all(p, ec); } } cleanup{dir};
        fs::create_directories(dir);
        const std::string path = (dir / "lucent.db").string();
        const auto month_files = [&]() {
            std::set<std::string> out;
            for (const auto& e : fs::directory_iterator(dir / "activity")) if (e.path().extension() == ".db") out.insert(e.path().stem().string());
            return out;
        };
        const auto raw_sql = [](const fs::path& file, const std::string& sql) {
            sqlite3* raw = nullptr;
            const bool ok = sqlite3_open(file.string().c_str(), &raw) == SQLITE_OK &&
                            sqlite3_exec(raw, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK;
            sqlite3_close(raw);
            return ok;
        };
        // What the totals say must be what adding up the events one by one says, for any range and search
        const auto same_as_events = [](const SqliteStore& db, const std::vector<std::string>& days, const std::string& filter) {
            const auto evs = db.list_activity_events(days, filter);
            const ActivitySummary a = db.activity_summary(days, filter, 1000), b = ActivityTracker::summarize(evs, nullptr, 1000);
            const auto by_label = [](const auto& list) {
                std::map<std::string, int64_t> m;
                for (const auto& i : list) m[i.label] += i.seconds;
                return m;
            };
            const auto by_cat = [](const ActivitySummary& s) {
                std::map<std::string, int64_t> m;
                for (const auto& c : s.categories) m[c.category] += c.seconds;
                return m;
            };
            bool ok = a.active_seconds == b.active_seconds && a.afk_seconds == b.afk_seconds && a.work_seconds == b.work_seconds &&
                      a.hobby_seconds == b.hobby_seconds && a.fun_seconds == b.fun_seconds && a.drift_seconds == b.drift_seconds &&
                      by_label(a.top_apps) == by_label(b.top_apps) && by_label(a.top_domains) == by_label(b.top_domains) &&
                      by_cat(a) == by_cat(b) && a.timeline.empty() == evs.empty() && a.timeline.size() <= 600;
            if (filter.empty()) {
                std::map<std::string, int64_t> hours, whole;
                for (const auto& h : db.list_hour_totals(days)) hours[h.day_bucket + h.category + (h.is_afk ? "*" : "")] += h.end_epoch_s - h.start_epoch_s;
                for (const auto& e : evs) whole[e.day_bucket + e.category + (e.is_afk ? "*" : "")] += e.end_epoch_s - e.start_epoch_s;
                int64_t windows = 0, all = 0;
                for (const auto& w : db.list_window_totals(days)) windows += w.end_epoch_s - w.start_epoch_s;
                for (const auto& [k, v] : whole) all += v;
                ok = ok && hours == whole && windows == all;
            }
            return ok;
        };

        std::vector<std::string> all_days;
        std::string device;
        ActivityEvent open_ev;
        {
            SqliteStore st;
            CHECK(st.open(path, false));
            CHECK(st.add_default_category_rules());
            auto rules = st.list_category_rules();
            device = st.device_id();
            CHECK(device.rfind("desktop-", 0) == 0);
            CHECK(month_files().empty() && st.activity_summary({}).active_seconds == 0);
            CHECK(!st.upsert_activity_event(open_ev)); // no day, no time

            // 100 days over four months, with windows coming back, sites, away time and events over several hours
            std::mt19937 rng(7);
            const std::vector<std::pair<std::string, std::string>> apps{{"Code.exe", ""}, {"chrome.exe", "reddit.com"}, {"chrome.exe", "ocw.mit.edu"},
                                                                       {"blender.exe", ""}, {"explorer.exe", ""}, {"KiCad.exe", ""}, {"AFK", ""}};
            const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
            const auto make = [&](const std::string& day, int64_t at, int secs) {
                const auto& [app, site] = apps[static_cast<size_t>(pick(7))];
                ActivityEvent ev{0, day, at, at + secs, app, "Title " + std::to_string(pick(40)), site, site.empty() ? "" : "https://" + site + "/", "", LifeBucket::Work, app == "AFK"};
                const auto c = ActivityTracker::classify(ev.app_exe, ev.window_title, ev.domain, ev.url, ev.is_afk, rules);
                ev.category = c.category;
                ev.bucket = c.bucket;
                return ev;
            };
            const int64_t noon = local_epoch_at(local_day_of(1765800000), 12 * 60);
            std::vector<ActivityEvent> bulk;
            for (int d = 0; d < 100; ++d) {
                int64_t at = noon - d * 86400;
                const std::string day = SqliteStore::compute_day_bucket(at, 4);
                all_days.push_back(day);
                for (int i = 0; i < 40; ++i) {
                    const int secs = 1 + pick(i == 0 ? 9000 : 300);
                    bulk.push_back(make(day, at, secs));
                    at += secs;
                }
            }
            CHECK(st.insert_activity_events_bulk(bulk) == 4000);
            std::set<std::string> want;
            for (const auto& d : all_days) want.insert(device + "-" + d.substr(0, 7));
            CHECK(want.size() >= 4 && month_files() == want);
            const std::vector<std::string> today{all_days[0]}, week(all_days.begin(), all_days.begin() + 7), month(all_days.begin(), all_days.begin() + 30);
            const auto check_all = [&](const SqliteStore& s) {
                for (const auto& days : {today, week, month, std::vector<std::string>{}}) {
                    for (const char* f : {"", "CODE", "title 1", "reddit", "drift", "%", "nothing here"}) {
                        if (!same_as_events(s, days, f)) return false;
                    }
                }
                return true;
            };
            CHECK(check_all(st) && st.list_activity_events({}).size() == 4000);
            CHECK(st.activity_summary({}, "nothing here").timeline.empty() && st.activity_summary({}, "%").active_seconds == 0);

            // The event of the window in use grows, changes title, and can be taken back
            open_ev = make(today[0], noon + 40000, 1);
            CHECK(st.upsert_activity_event(open_ev) && open_ev.id > 0);
            for (const int secs : {30, 4000, 9000}) {
                open_ev.end_epoch_s = open_ev.start_epoch_s + secs;
                open_ev.window_title = "Growing " + std::to_string(secs);
                const int64_t id = open_ev.id;
                CHECK(st.upsert_activity_event(open_ev) && open_ev.id == id && same_as_events(st, today, ""));
            }
            CHECK(st.list_activity_events(today).size() == 41 && st.list_activity_events(today, "growing 9000").size() == 1);
            ActivityEvent brief = make(today[0], noon + 60000, 1);
            CHECK(st.upsert_activity_event(brief) && brief.id > 0);
            brief.end_epoch_s = brief.start_epoch_s;
            CHECK(st.upsert_activity_event(brief) && st.list_activity_events(today).size() == 41 && check_all(st));

            // A new rule moves history, and only what it covers
            const int64_t code = st.activity_summary({}, "code.exe").active_seconds;
            CHECK(code > 0 && st.upsert_category_rule(CategoryRule{"cr_c", MatchRules{"Code.exe", "", "", "", "", "", "", ""}, "Craft", LifeBucket::Hobby}));
            rules = st.list_category_rules();
            CHECK(st.reclassify_activity_events(rules) == static_cast<int>(st.list_activity_events({}, "code.exe").size()));
            CHECK(st.reclassify_activity_events(rules) == 0 && check_all(st));
            CHECK(st.activity_summary({}, "craft").active_seconds == code);

            // Progress reads the hours as it would the events
            ProgressOptions opts{};
            for (const int range : {1, 7, 30, 0}) {
                opts.range_days = range;
                const auto days = range == 0 ? std::vector<std::string>{} : SqliteStore::compute_recent_day_buckets(noon, 60, 4);
                const auto a = ActivityTracker::compute_progress(noon, 4, opts, {}, st.list_hour_totals(days));
                const auto b = ActivityTracker::compute_progress(noon, 4, opts, {}, st.list_activity_events(days));
                CHECK(a.work_seconds == b.work_seconds && a.hobby_seconds == b.hobby_seconds && a.drift_seconds == b.drift_seconds &&
                      a.qualified_days == b.qualified_days && a.intentional_pct == b.intentional_pct && a.prior_drift_seconds == b.prior_drift_seconds);
            }

            // Limit use: the open span is replaced as it grows; other devices' time counts once
            const std::string day = today[0];
            CHECK(st.add_usage_span({"s1", "lim", "", day, 1000, 1060, false}));
            CHECK(st.add_usage_span({"s1", "lim", "", day, 1000, 1600, false}));
            CHECK(st.list_usage_spans({day}).size() == 1 && st.compute_used_seconds("lim", day) == 600);
            CHECK(st.add_usage_span({"s2", "lim", "phone-1", day, 1300, 1900, false}) && st.compute_used_seconds("lim", day) == 900);
            CHECK(st.add_usage_span({"s3", "lim", "", day, 5000, 6000, true}) && st.compute_used_seconds("lim", day) == 900);
            CHECK(month_files().count("phone-1-" + day.substr(0, 7)) == 1);
            const auto lim = st.list_limit_totals({day});
            CHECK(lim.size() == 1 && lim[0].service_id == "lim" && lim[0].end_epoch_s - lim[0].start_epoch_s == 900);
            CHECK(st.list_limit_totals({all_days[1]}).empty() && st.compute_used_seconds("lim", all_days[1]) == 0);
        }

        // Closed, every file is whole; deleted, outdated or damaged totals are worked out again
        for (const auto& e : fs::recursive_directory_iterator(dir)) CHECK(e.path().extension() == ".db" || e.is_directory());
        const fs::path this_month = dir / "activity" / (device + "-" + all_days[0].substr(0, 7) + ".db");
        int64_t before = 0;
        for (int pass = 0; pass < 5; ++pass) {
            if (pass == 1) CHECK(fs::remove(dir / "activity-totals.db"));
            if (pass == 2) CHECK(raw_sql(this_month, "UPDATE events SET secs=secs+5 WHERE id=1; UPDATE about SET value=value+1 WHERE key='changes';"));
            if (pass == 3) { std::ofstream bad(dir / "activity-totals.db", std::ios::binary | std::ios::trunc); bad << std::string(9000, 'x'); }
            if (pass == 4) CHECK(fs::remove(dir / "activity" / (device + "-" + all_days.back().substr(0, 7) + ".db")));
            SqliteStore st;
            CHECK(st.open(path, false) && st.device_id() == device);
            const auto sum = st.activity_summary({});
            const int64_t total = sum.active_seconds + sum.afk_seconds;
            if (pass == 1 || pass == 3) CHECK(total == before);
            if (pass == 2) CHECK(total > before && (total - before) % 5 == 0);
            if (pass == 4) CHECK(total > 0 && total < before);
            before = total;
            CHECK(same_as_events(st, {}, "") && same_as_events(st, {all_days[0]}, "") && same_as_events(st, {}, "title 2"));
            CHECK(st.compute_used_seconds("lim", all_days[0]) == 900 && st.activity_summary({}, "craft").active_seconds > 0);
        }

        // Deleting all data takes the files too, and recording goes on
        {
            SqliteStore st;
            CHECK(st.open(path, false) && st.clear_all_user_data());
            CHECK(month_files().empty() && st.activity_summary({}).active_seconds == 0 && st.list_limit_totals({}).empty());
            CHECK(st.compute_used_seconds("lim", all_days[0]) == 0);
            open_ev.end_epoch_s += 10; // stored before, still open
            CHECK(st.upsert_activity_event(open_ev) && st.list_activity_events({}).size() == 1 && same_as_events(st, {}, ""));
            CHECK(month_files().size() == 1);
        }
    }

    // Activity kept in the database itself moves to files once, with time that was counted twice taken out
    {
        const auto ev = [](int64_t id, int64_t a, int64_t b, const char* app) {
            return ActivityEvent{id, "2026-12-01", a, b, app, "", "", "", "", LifeBucket::Work, false};
        };
        const auto shape = [](const std::vector<ActivityEvent>& list) {
            std::string out;
            for (const auto& e : list) out += e.app_exe + std::to_string(e.start_epoch_s) + "-" + std::to_string(e.end_epoch_s) + " ";
            return out;
        };
        // Switches within one second, repeats of one window, a gap, and one event inside another
        CHECK(shape(ActivityTracker::without_overlaps({ev(1, 10, 11, "a"), ev(2, 10, 11, "b"), ev(3, 10, 11, "a"), ev(4, 11, 12, "a"), ev(5, 11, 15, "a")})) == "a10-15 ");
        CHECK(shape(ActivityTracker::without_overlaps({ev(2, 40, 50, "b"), ev(1, 10, 100, "a"), ev(3, 45, 60, "c"), ev(4, 200, 210, "a")})) ==
              "a10-40 b40-45 c45-60 a60-100 a200-210 ");
        CHECK(shape(ActivityTracker::without_overlaps({ev(1, 10, 20, "a"), ev(2, 10, 12, "b"), ev(3, 5, 5, "c")})) == "b10-12 a12-20 ");
        CHECK(ActivityTracker::without_overlaps({}).empty());

        // The recorder no longer makes them: of windows used within one second only the last keeps it
        ActivityTracker live;
        const auto see = [&](int64_t at, const char* app) { return live.on_sample({at, "2026-12-01", app, "t", "", "", false}, {}); };
        CHECK(!see(1000, "a.exe") && !see(1000, "b.exe") && !see(1000, "a.exe") && !see(1000, "c.exe"));
        const auto c_fin = see(1003, "d.exe");
        CHECK(c_fin && c_fin->app_exe == "c.exe" && c_fin->start_epoch_s == 1000 && c_fin->end_epoch_s == 1001);
        live.current_event_mut()->id = 77; // stored in the meantime: returned with no length, to be removed
        const auto d_fin = see(1003, "e.exe");
        CHECK(d_fin && d_fin->id == 77 && d_fin->end_epoch_s == d_fin->start_epoch_s);

        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / ("lucent_move_" + std::to_string(std::random_device{}()));
        struct Cleanup { fs::path p; ~Cleanup() { std::error_code ec; fs::remove_all(p, ec); } } cleanup{dir};
        fs::create_directories(dir);
        const std::string path = (dir / "lucent.db").string();
        const std::string old_tables =
            "CREATE TABLE IF NOT EXISTS activity_events (id INTEGER PRIMARY KEY AUTOINCREMENT, day_bucket TEXT NOT NULL, start_epoch_s INTEGER NOT NULL, "
            "end_epoch_s INTEGER NOT NULL, app_exe TEXT NOT NULL, window_title TEXT NOT NULL, domain TEXT NOT NULL DEFAULT '', "
            "url TEXT NOT NULL DEFAULT '', category TEXT NOT NULL DEFAULT 'Uncategorized', bucket INTEGER NOT NULL DEFAULT 0, is_afk INTEGER NOT NULL DEFAULT 0);"
            "CREATE TABLE IF NOT EXISTS usage_spans (span_id TEXT PRIMARY KEY, service_id TEXT NOT NULL, device_id TEXT NOT NULL, day_bucket TEXT NOT NULL, "
            "start_epoch_s INTEGER NOT NULL, end_epoch_s INTEGER NOT NULL, contextual_exempt INTEGER NOT NULL DEFAULT 0);";
        const auto raw = [&](const std::string& sql) {
            sqlite3* rdb = nullptr;
            const bool ok = sqlite3_open(path.c_str(), &rdb) == SQLITE_OK && sqlite3_exec(rdb, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK;
            sqlite3_close(rdb);
            return ok;
        };
        const int64_t nov = local_epoch_at(local_day_of(1764000000), 12 * 60), dec = nov + 20 * 86400;
        const std::string nov_day = SqliteStore::compute_day_bucket(nov, 4), dec_day = SqliteStore::compute_day_bucket(dec, 4);
        CHECK(nov_day.substr(0, 7) != dec_day.substr(0, 7));
        const auto row = [](const std::string& day, int64_t at, int secs, const std::string& app) {
            return "INSERT INTO activity_events (day_bucket, start_epoch_s, end_epoch_s, app_exe, window_title) VALUES ('" + day + "', " +
                   std::to_string(at) + ", " + std::to_string(at + secs) + ", '" + app + "', 'w');";
        };
        CHECK(raw(old_tables + row(nov_day, nov, 100, "Code.exe") + row(nov_day, nov + 100, 1, "Code.exe") + row(nov_day, nov + 100, 1, "Code.exe") +
                  row(dec_day, dec, 60, "KiCad.exe") + row("odd", dec + 60, 40, "KiCad.exe") +
                  "INSERT INTO usage_spans VALUES ('sp', 'lim', 'windows-pc', '" + dec_day + "', 1000, 1600, 0), ('sq', 'lim', 'windows-pc', '" + dec_day + "', 1500, 1700, 0);"));
        {
            // The files cannot be made: everything stays where it was
            std::ofstream(dir / "activity") << "in the way";
            SqliteStore st;
            CHECK(st.open(path, false) && st.list_activity_events({}).empty());
            st.close();
            CHECK(raw("SELECT id FROM activity_events; SELECT span_id FROM usage_spans;"));
            CHECK(fs::remove(dir / "activity"));
        }
        for (int pass = 0; pass < 2; ++pass) { // once
            SqliteStore st;
            CHECK(st.open(path, false));
            CHECK(st.activity_summary({}).active_seconds == 201 && st.activity_summary({nov_day}).active_seconds == 101);
            CHECK(st.list_activity_events({}).size() == 2 && st.compute_used_seconds("lim", dec_day) == 700);
            st.close();
            CHECK(!raw("SELECT id FROM activity_events;") && !raw("SELECT span_id FROM usage_spans;"));
        }
        // Cut short after November, as by a power cut: it goes on with December and adds nothing twice
        std::string dev;
        { SqliteStore st; CHECK(st.open(path, false)); dev = st.device_id(); }
        CHECK(raw(old_tables + row(nov_day, nov, 500, "Code.exe") + row(dec_day, dec + 500, 50, "KiCad.exe") + "UPDATE device SET activity_import='cut';"));
        {
            sqlite3* m = nullptr;
            CHECK(sqlite3_open((dir / "activity" / (dev + "-" + nov_day.substr(0, 7) + ".db")).string().c_str(), &m) == SQLITE_OK);
            CHECK(sqlite3_exec(m, "INSERT INTO about VALUES ('import cut', 1);", nullptr, nullptr, nullptr) == SQLITE_OK);
            sqlite3_close(m);
            SqliteStore st;
            CHECK(st.open(path, false));
            CHECK(st.activity_summary({nov_day}).active_seconds == 101 && st.activity_summary({}).active_seconds == 251);
        }
    }

    // Session restore keeps 5-min mode; stopping a block does not resurrect it on next launch
    {
        SqliteStore sdb;
        CHECK(sdb.open(":memory:", /*seed_if_empty=*/false));
        TaskBlock tb{};
        tb.id = "t_restore";
        tb.title = "Write report";
        tb.duration_minutes = 50;
        tb.strictness = Strictness::L1_Gentle; // a strict block is not replaced (below)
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
    // A strict block is not replaced by another one, and Lockdown ends early only through stop_active
    {
        SqliteStore sdb;
        CHECK(sdb.open(":memory:", /*seed_if_empty=*/false));
        TaskBlock a{};
        a.id = "t_a"; a.title = "Essay"; a.duration_minutes = 50; a.strictness = Strictness::L2_Focused;
        TaskBlock b = a;
        b.id = "t_b"; b.title = "Break"; b.strictness = Strictness::L1_Gentle;
        CHECK(sdb.upsert_task(a) && sdb.upsert_task(b));
        const int64_t t0 = local_epoch_at(local_day_of(static_cast<int64_t>(std::time(nullptr))), 12 * 60);
        SchedulerEngine s(sdb);
        const auto ad_hoc = [&]() {
            return s.start_ad_hoc("Quick", "", "", LifeBucket::Fun, Strictness::L1_Gentle, 10, PadConfig{}, false, t0);
        };
        CHECK(s.start_task("t_a", false, t0));
        CHECK(!s.start_task("t_b", false, t0) && !ad_hoc());
        CHECK(s.session().task_id == "t_a" && sdb.get_task("t_a")->active && !sdb.get_task("t_b")->active);
        CHECK(s.pause_for(5) && !s.session().running); // Focused pauses, and is still not replaced
        CHECK(!ad_hoc());
        s.stop_active(t0, true);

        // A Gentle one is, and the time it ran is logged
        CHECK(s.start_task("t_b", false, t0));
        s.session().elapsed_seconds = 600;
        CHECK(ad_hoc());
        const auto logs = sdb.list_session_logs({});
        CHECK(logs.size() == 1 && logs[0].title == "Break" && logs[0].duration_sec == 600 && !logs[0].completed);
        CHECK(!sdb.get_task("t_b")->active);
        s.stop_active(t0, false);

        a.strictness = Strictness::L3_Lockdown;
        CHECK(sdb.upsert_task(a) && s.start_task("t_a", false, t0));
        CHECK(!s.pause_for(5) && s.session().running);
        CHECK(!s.complete_active(t0) && s.session().active);
        s.session().remaining_seconds = 1;
        CHECK(s.tick(1, t0 + 100).soft_block_ended);
        CHECK(s.complete_active(t0 + 100) && !s.session().active); // its time is up
    }

    // Pausing: 15 minutes at most, one for every 10 minutes of the block, and as long again before the next
    {
        SqliteStore sdb;
        CHECK(sdb.open(":memory:", /*seed_if_empty=*/false));
        const int64_t t0 = local_epoch_at(local_day_of(static_cast<int64_t>(std::time(nullptr))), 12 * 60);
        const auto start = [&](SchedulerEngine& s, int minutes, Strictness lvl) {
            s.stop_active(t0, false);
            return s.start_ad_hoc("Essay", "", "", LifeBucket::Work, lvl, minutes, PadConfig{}, false, t0);
        };
        SchedulerEngine s(sdb);
        for (const auto& [minutes, pauses] : std::vector<std::pair<int, int>>{{5, 1}, {10, 1}, {19, 1}, {25, 2}, {60, 6}}) {
            CHECK(start(s, minutes, Strictness::L2_Focused));
            CHECK(pause_state(s.session()).left == pauses && pause_state(s.session()).can);
        }
        CHECK(start(s, 30, Strictness::L2_Focused));
        CHECK(pause_label(pause_state(s.session())) == "Pause (3 left)" && session_guards(s.session()));
        CHECK(s.pause_for(30) && s.session().pause_left_sec == 900); // capped
        CHECK(!s.pause_for(5) && !session_guards(s.session()));
        s.tick(899, t0 + 899);
        CHECK(!session_guards(s.session()));
        s.tick(1, t0 - 5000); // its time is over, whatever the clock was set to: blocked again, and the block still stands
        CHECK(session_guards(s.session()) && !s.session().running && s.session().remaining_seconds == 1800);
        s.tick(300, t0 + 1200);
        s.resume(); // 20 minutes in all
        CHECK(s.session().running && s.session().pause_wait_sec == 1200);
        s.tick(721, t0 + 1921);
        CHECK(!s.pause_for(5) && pause_label(pause_state(s.session())) == "Pause in 8 min");
        CHECK(pause_problem(s.session()) == "You can pause again in 8 min.");
        s.tick(479, t0 + 2400);
        CHECK(s.pause_for(5) && s.session().remaining_seconds == 600);
        s.tick(10, t0 + 2410);
        // It goes on after a restart, pauses used and all
        s.save_session(t0 + 2410, true);
        SchedulerEngine again(sdb);
        CHECK(again.restore_session(t0 + 2420) && again.session().pauses_used == 2 && again.session().pause_left_sec == 280);
        again.tick(40, t0 + 2460);
        again.shorten_to(600); // shortening resumes, and is no way round the wait
        CHECK(again.session().running && again.session().remaining_seconds == 600 && again.session().pause_wait_sec == 60);
        CHECK(pause_label(pause_state(again.session())) == "Pause in 1 min"); // 20 minutes run and 10 left: one of 3 remains
        CHECK(start(s, 30, Strictness::L3_Lockdown) && !s.pause_for(5) && !pause_state(s.session()).can);

        // A Gentle block pauses as often and as long as one likes, one right after another
        CHECK(start(s, 5, Strictness::L1_Gentle));
        for (int i = 0; i < 12; ++i) {
            CHECK(pause_label(pause_state(s.session())) == "Pause" && pause_problem(s.session()).empty() && s.pause_for(90));
            CHECK(session_on_pause(s.session()) && s.session().pause_left_sec == 5400 && !pause_state(s.session()).can);
            s.tick(3000, t0 + 3000);
            s.resume();
            CHECK(s.session().running && s.session().pause_wait_sec == 0 && s.session().pauses_used == 0 && s.session().remaining_seconds == 300);
        }
        CHECK(s.pause_for(45));
        s.tick(2700, t0 + 9000); // a time that was chosen still ends, so that it asks
        CHECK(!session_on_pause(s.session()) && !s.session().running);
        s.resume();
        CHECK(s.pause_for(0));
        s.tick(3 * 86400, t0 + 3 * 86400);
        CHECK(session_on_pause(s.session()) && s.session().remaining_seconds == 300);
        s.save_session(t0 + 3 * 86400, true);
        SchedulerEngine later(sdb);
        CHECK(later.restore_session(t0 + 3 * 86400 + 60) && session_on_pause(later.session()));
        // Made stricter meanwhile: it is no way to an endless pause there
        later.session().strictness = Strictness::L2_Focused;
        CHECK(!session_on_pause(later.session()) && session_guards(later.session()));
        later.resume();
        CHECK(later.session().running && pause_state(later.session()).limited);
    }

    // A habit puts the block on hold and it goes on afterwards, its blocking on all along; Start Now ends any block
    {
        SqliteStore sdb;
        CHECK(sdb.open(":memory:", /*seed_if_empty=*/false));
        const int64_t t0 = local_epoch_at(local_day_of(static_cast<int64_t>(std::time(nullptr))), 12 * 60);
        TaskBlock a{};
        a.id = "t_a"; a.title = "Essay"; a.duration_minutes = 60; a.strictness = Strictness::L3_Lockdown;
        TaskBlock b = a;
        b.id = "t_b"; b.title = "Meeting"; b.strictness = Strictness::L2_Focused;
        CHECK(sdb.upsert_task(a) && sdb.upsert_task(b));
        SchedulerEngine s(sdb);
        const auto habit = [&](SchedulerEngine& e, const char* title, int64_t at) {
            return e.start_ad_hoc(title, "", "", LifeBucket::Hobby, Strictness::L1_Gentle, 5, PadConfig{}, false, at, "habit", "09:00");
        };
        CHECK(s.start_task("t_a", false, t0) && !s.held() && &s.guarded() == &s.session());
        s.tick(600, t0 + 600);
        CHECK(habit(s, "Water", t0 + 600) && s.held() && s.held()->title == "Essay" && s.session().title == "Water");
        CHECK(session_is_locked(s.guarded()) && session_guards(s.guarded()) && !session_guards(s.session()));
        CHECK(s.is_session_task("t_a") && sdb.get_task("t_a")->active);
        CHECK(!s.start_task("t_b", false, t0 + 610) && !s.start_ad_hoc("X", "", "", LifeBucket::Fun, Strictness::L1_Gentle, 10, PadConfig{}, false, t0 + 610));
        s.tick(60, t0 + 660);
        s.save_session(t0 + 660);
        {
            SchedulerEngine again(sdb); // also over a restart
            CHECK(again.restore_session(t0 + 670) && again.held() && again.held()->remaining_seconds == 3000 && again.session().remaining_seconds == 230);
            CHECK(again.held()->strictness == Strictness::L3_Lockdown);
        }
        CHECK(habit(s, "Stretch", t0 + 700) && s.session().title == "Stretch" && s.held() && s.held()->title == "Essay"); // one after another
        CHECK(s.tick(300, t0 + 1000).soft_block_ended && s.complete_block(t0 + 1000).empty());
        CHECK(!s.held() && s.session().title == "Essay" && s.session().running && s.session().remaining_seconds == 3000);
        CHECK(sdb.get_task("t_a")->active && s.tick(1, t0 + 1001).fired_reminders.empty() && s.session().remaining_seconds == 2999);
        CHECK(habit(s, "Water", t0 + 1100) && s.cancel_active(t0 + 1110) && s.session().title == "Essay"); // cancelled: the same
        // Start Now, in Lockdown too: what ran is logged, not finished
        CHECK(habit(s, "Water", t0 + 1200) && s.start_task("t_b", false, t0 + 1300, /*over_strict=*/true));
        CHECK(!s.held() && s.session().title == "Meeting" && !sdb.get_task("t_a")->active && !sdb.get_task("t_a")->completed);
        const auto logs = sdb.list_recent_session_logs(1);
        CHECK(logs.size() == 1 && logs[0].title == "Essay" && !logs[0].completed && logs[0].duration_sec == 601);
        // A pause goes on counting while a habit holds the block
        CHECK(s.pause_for(5) && habit(s, "Water", t0 + 1400) && !session_guards(s.guarded()));
        s.tick(299, t0 + 1699);
        CHECK(!session_guards(s.guarded()));
        s.tick(1, t0 + 1700);
        CHECK(session_guards(s.guarded()));
        s.stop_all(t0 + 1800, false);
        CHECK(!s.session().active && !s.held() && !sdb.get_task("t_b")->active);
    }

    // What was missed on earlier days is told once, the last time of each, except days off and what was done
    {
        SqliteStore sdb;
        CHECK(sdb.open(":memory:", /*seed_if_empty=*/false));
        const int64_t mon = days_from_civil(2026, 12, 28);
        const auto at = [&](int64_t day, int h, int m = 0) { return local_epoch_at(day, h * 60 + m); };
        const auto add = [&](const char* id, const char* start, int64_t day, bool daily) {
            TaskBlock t{};
            t.id = id; t.title = id; t.start_time = start; t.start_date = day_key(day);
            if (daily) t.repeat = RepeatRule::daily();
            return sdb.upsert_task(t);
        };
        CHECK(add("gym", "22:00", mon, true) && add("read", "21:00", mon, true) && add("call", "23:00", mon + 2, false) && add("old", "10:00", mon + 1, false));
        CHECK(sdb.mark_task_completed_for_day("read", day_key(mon + 2)) && sdb.mark_task_completed_for_day("read", day_key(mon + 1)));
        SchedulerEngine s(sdb);
        // Last seen on Tuesday at noon, opened again on Thursday at 09:00
        const auto m = s.collect_missed_reminders(at(mon + 3, 9), at(mon + 1, 12));
        CHECK(m.fire_now.empty() && m.stale.size() == 2 && m.stale[0].title == "gym" && m.stale[1].title == "call");
        CHECK(reminder_when(m.stale[0], at(mon + 3, 9)) == "Missed yesterday at 22:00" && missed_when(at(mon, 9), at(mon + 3, 9)) == "Mon 28 Dec at 09:00");
        CHECK(s.collect_missed_reminders(at(mon + 3, 10), at(mon + 1, 12)).stale.empty());
        CHECK(sdb.set_day_off(day_key(mon + 3), true) && s.collect_missed_reminders(at(mon + 4, 9), at(mon + 3, 9)).stale.empty()); // that day was off

        // Unanswered ones survive a restart, once each, without those answered another way
        auto list = m.stale;
        add_once(list, m.stale[0]);
        CHECK(list.size() == 2 && list[1].title == "gym");
        SchedulerEngine again(sdb);
        const auto back = again.reminders_from_text(reminders_to_text(list));
        CHECK(back.size() == 2 && back[1].title == "gym" && back[1].fire_epoch_s == at(mon + 2, 22) && back[1].trigger_reason == "22:00");
        CHECK(sdb.set_task_completed("call", true) && again.reminders_from_text(reminders_to_text(list)).size() == 1 && again.reminders_from_text("junk\n\t\n").empty());
    }

    // A day begins at 04:00 on the clock, also on the night the clocks change
    {
#ifdef _WIN32
        const auto zone = [](const char* tz) { _putenv_s("TZ", tz); _tzset(); };
#else
        const auto zone = [](const char* tz) { if (*tz) setenv("TZ", tz, 1); else unsetenv("TZ"); tzset(); };
#endif
        zone("EST5EDT");
        for (const auto& [y, mo, d] : std::vector<std::tuple<int, int, int>>{{2026, 3, 8}, {2026, 11, 1}, {2026, 7, 1}}) {
            const int64_t day = days_from_civil(y, mo, d);
            CHECK(SqliteStore::compute_day_bucket(local_epoch_at(day, 4 * 60) - 1, 4) == day_key(day - 1));
            CHECK(SqliteStore::compute_day_bucket(local_epoch_at(day, 4 * 60), 4) == day_key(day));
            CHECK(SqliteStore::compute_recent_day_buckets(local_epoch_at(day, 4 * 60 + 5), 2, 4) == (std::vector<std::string>{day_key(day), day_key(day - 1)}));
        }
        zone("");
    }

    // An appeal is approved for good, or once: until the block ends, or without one until the daily reset
    {
        const auto said = [](const std::string& text) {
            return GeminiClient::parse_verification_response(R"({"candidates":[{"content":{"parts":[{"text":")" + text + R"("}]}}]})", true);
        };
        CHECK(said("VERDICT: ALWAYS The docs are needed every time.").always && said("VERDICT: ALWAYS x").passed);
        CHECK(said("**VERDICT: ONCE** One call.").passed && !said("**VERDICT: ONCE** One call.").always);
        CHECK(said("VERDICT: ONCE One call.").reasoning == "One call.");
        CHECK(said("VERDICT: PASS Fine.").passed && !said("VERDICT: PASS Fine.").always && !said("VERDICT: FAIL No.").passed);
        const std::string once = GeminiClient::build_helium_appeal_request("Essay", "", "", "A call", 0.5f, false);
        const std::string always = GeminiClient::build_helium_appeal_request("Essay", "", "", "A call", 0.5f, true);
        CHECK(once.find("VERDICT: ALWAYS") == std::string::npos && always.find("VERDICT: ALWAYS") != std::string::npos);

        SqliteStore sdb;
        CHECK(sdb.open(":memory:", /*seed_if_empty=*/false));
        ActiveSession s{};
        s.active = s.running = true;
        s.title = "Study Physics"; s.strictness = Strictness::L2_Focused; s.started_epoch_s = 1000;
        const GuardTarget chat{"Discord.exe", "#general", "", ""}, call{"Discord.exe", "Voice call", "", ""}, page{"browser", "A", "a.example", "https://a.example/"};
        CategoryRule never{};
        never.id = "svc_d"; never.name = "Discord"; never.rules.exe = "Discord.exe"; never.daily_limit_sec = 0;
        DecisionCache cache;
        const auto allowed = [&](const DecisionCache& c, const GuardTarget& t, const ActiveSession& in) {
            return GuardEngine::evaluate(t, in, {never}, {}, c, false).verdict == GuardVerdict::Allow;
        };
        CHECK(!allowed(cache, chat, s));
        const std::string key = GuardEngine::evaluate(chat, s, {never}, {}, cache, false).cache_target;
        CHECK(GuardEngine::appeal_target(chat, key) == "Discord.exe" && GuardEngine::appeal_target(page, "https://a.example/ A") == "https://a.example/ A");
        cache.pin_allow("Study Physics", GuardEngine::appeal_target(chat, key), "helium", 0.94f, &sdb, GuardEngine::once_scope(s, "2026-12-29"));
        CHECK(allowed(cache, chat, s) && allowed(cache, call, s)); // whatever its window shows
        CHECK(!allowed(cache, chat, ActiveSession{}));             // and in this block only
        cache.expire_once(s, "2026-12-29", &sdb);
        DecisionCache restarted;
        restarted.load_from_store(sdb);
        restarted.expire_once(s, "2026-12-29", &sdb);
        CHECK(allowed(cache, chat, s) && allowed(restarted, chat, s));
        ActiveSession later = s;
        later.started_epoch_s = 9000; // the same task again
        cache.expire_once(later, "2026-12-29", &sdb);
        restarted.load_from_store(sdb);
        CHECK(!allowed(cache, chat, later) && restarted.list_entries().empty());
        // Without a block: until the reset, through a block in between
        cache.pin_allow("general", "Discord.exe", "helium", 0.94f, &sdb, GuardEngine::once_scope(ActiveSession{}, "2026-12-29"));
        cache.expire_once(later, "2026-12-29", &sdb);
        CHECK(allowed(cache, chat, ActiveSession{}));
        cache.expire_once(ActiveSession{}, "2026-12-30", &sdb);
        CHECK(!allowed(cache, chat, ActiveSession{}));

        // For good, pages are listed with the block as apps are: this page only, under any title
        const GuardTarget video{"browser", "Lecture 1 - YouTube", "youtube.com", "https://www.youtube.com/watch?v=MIT801&t=1#top"};
        const GuardTarget other{"browser", "Cats - YouTube", "youtube.com", "https://www.youtube.com/watch?v=MIT801&t=12"};
        MatchRules wl{};
        wl.url = rule_match::site_pattern("wikipedia.org");
        CHECK(rule_match::allow_target(wl, video) && rule_match::allow_target(wl, video)); // once
        CHECK(rule_match::rules_summary(wl) == "wikipedia.org, youtube.com/watch?v=MIT801&t=1" && rule_match::allowed_problem(wl).message.empty());
        CHECK(rule_match::match_allowed(wl, {"zen.exe", "Another title", "", "https://www.youtube.com/watch?v=MIT801&t=1"}) && !rule_match::match_allowed(wl, other));
        CHECK(rule_match::match_allowed(wl, {"browser", "Entropy", "", "https://en.wikipedia.org/wiki/Entropy"}));
        MatchRules by_title{}; // no address is known without the extension
        CHECK(rule_match::allow_target(by_title, {"zen.exe", "(2) Lecture (1) - YouTube \xE2\x80\x94 Zen Browser", "", ""}) && by_title.exe.empty());
        CHECK(rule_match::match_allowed(by_title, {"zen.exe", "Lecture (1) - YouTube", "", ""}) && !rule_match::match_allowed(by_title, {"zen.exe", "Lecture 1 - YouTube", "", ""}));
        CHECK(!rule_match::allow_target(by_title, {"zen.exe", "Zen Browser", "", ""}));
        MatchRules phone{};
        CHECK(rule_match::allow_target(phone, {"com.discord", "", "", ""}) && phone.package == "^com\\.discord$" && phone.exe.empty());
        MatchRules barred{};
        barred.not_url = rule_match::site_pattern("youtube.com");
        const MatchRules as_was = barred;
        CHECK(!rule_match::allow_target(barred, video) && barred == as_was); // what the block excludes stays excluded

        // One approved before that moves to the block when it is used; taken out there, it is judged again
        TaskBlock study{};
        study.id = "study"; study.title = "Study Physics";
        CHECK(sdb.upsert_task(study));
        s.task_id = "study";
        const auto source = [&](const ActiveSession& in) { return GuardEngine::evaluate(video, in, {}, {}, cache, false).source; };
        const std::string vkey = GuardEngine::build_cache_target(GuardEngine::enrich_target(video));
        cache.pin_allow("Study Physics", vkey, "helium", 0.94f, &sdb, GuardEngine::once_scope(s, "2026-12-29"));
        CHECK(source(s) == "helium" && !GuardEngine::list_approval(sdb, cache, s, video)); // once is not for good
        cache.pin_allow("Study Physics", vkey, "helium", 0.94f, &sdb);
        cache.pin_allow("Study Physics", vkey + " (old title)", "helium", 0.94f, &sdb);
        CHECK(!GuardEngine::list_approval(sdb, cache, s, other) && GuardEngine::list_approval(sdb, cache, s, video));
        s.allowed = sdb.get_task("study")->allowed;
        CHECK(rule_match::rules_summary(s.allowed) == "youtube.com/watch?v=MIT801&t=1" && source(s) == "task-whitelist");
        s.allowed = {};
        restarted.load_from_store(sdb);
        CHECK(source(s) == "local-allow" && restarted.list_entries().empty());
    }

    // Allowed after Park & Close: no limit off duty, and still judged in a block
    {
        SqliteStore sdb;
        CHECK(sdb.open(":memory:", /*seed_if_empty=*/false));
        CategoryRule disc{}, feeds{};
        disc.id = "a"; disc.name = "Discord"; disc.rules.exe = "Discord.exe"; disc.daily_limit_sec = 3600; disc.checkin_every_sec = 600; disc.allow_off_duty = true;
        disc.category = "Fun"; disc.bucket = LifeBucket::Fun;
        feeds.id = "b"; feeds.name = "Social feeds"; feeds.rules.url = "x\\.com"; feeds.daily_limit_sec = 0;
        feeds.category = categories::kDrift; feeds.bucket = LifeBucket::Fun;
        CHECK(sdb.upsert_category_rule(disc) && sdb.upsert_category_rule(feeds));
        const auto rules = sdb.list_category_rules();
        CHECK(rules.size() == 2 && categories::off_duty_names(rules) == "Discord");
        for (const auto& r : rules) CHECK(r.allow_off_duty == (r.id == "a"));
        const GuardTarget chat{"Discord.exe", "#general", "", ""}, feed{"browser", "Home / X", "x.com", "https://x.com/"};
        const std::unordered_map<std::string, int64_t> spent{{"a", 3600}};
        const auto judge_at = [&](const GuardTarget& t, bool off, const ActiveSession& s) {
            return GuardEngine::evaluate(t, s, categories::in_force(rules, off), spent, DecisionCache{}, false);
        };
        CHECK(judge_at(chat, false, {}).verdict == GuardVerdict::Block && judge_at(chat, true, {}).verdict == GuardVerdict::Allow);
        CHECK(judge_at(feed, false, {}).verdict == GuardVerdict::Block && judge_at(feed, true, {}).verdict == GuardVerdict::Block);
        CHECK(!GuardEngine::find_matching_service(categories::in_force(rules, true), chat)); // nor is its time counted
        ActiveSession work{};
        work.active = work.running = true;
        work.title = "Essay"; work.strictness = Strictness::L2_Focused;
        CHECK(judge_at(chat, true, work).needs_ai_check);
        CategoryRule x = disc, y = disc, z = disc;
        x.name = "Steam"; y.name = "Reddit"; z.name = "YouTube";
        CHECK(categories::off_duty_names({disc, x}) == "Discord and Steam" && categories::off_duty_names({disc, x, y}) == "Discord, Steam and Reddit");
        CHECK(categories::off_duty_names({disc, x, y, z}) == "Discord, Steam and 2 more" && categories::off_duty_names({feeds}).empty());
    }

    // A looser limit waits for a reset 6 hours away or more; a stricter one counts at once
    {
        const int64_t day = local_day_of(static_cast<int64_t>(std::time(nullptr)));
        const auto at = [&](int64_t d, int h, int m = 0) { return local_epoch_at(d, h * 60 + m); };
        CHECK(categories::looser_from(at(day, 15), 4) == at(day + 1, 4));
        CHECK(categories::looser_from(at(day, 21, 59), 4) == at(day + 1, 4) && categories::looser_from(at(day, 22, 1), 4) == at(day + 2, 4));
        CHECK(categories::looser_from(at(day, 3, 55), 4) == at(day + 1, 4) && categories::looser_from(at(day, 4), 4) == at(day + 1, 4));

        const int64_t now = at(day, 15);
        CategoryRule yt{};
        yt.id = "yt"; yt.name = "YouTube"; yt.category = "Fun"; yt.bucket = LifeBucket::Fun;
        yt.rules.url = rule_match::site_pattern("youtube.com");
        yt.daily_limit_sec = 1800; yt.checkin_every_sec = 600;
        const auto edit = [&](auto change) { CategoryRule e = yt; change(e); return categories::split_edit(&yt, e, now, 4); };
        CHECK(!edit([](CategoryRule&) {}).later);
        const auto more = edit([](CategoryRule& r) { r.daily_limit_sec = 3600; r.name = "Videos"; });
        CHECK(more.later && more.later->due_s == at(day + 1, 4) && more.now.daily_limit_sec == 1800 && more.now.name == "Videos" && more.later->to.daily_limit_sec == 3600);
        const auto none = edit([](CategoryRule& r) { r.daily_limit_sec = -1; r.checkin_every_sec = 0; });
        CHECK(none.later && none.now.daily_limit_sec == 1800 && none.now.checkin_every_sec == 600 && !none.later->to.has_limit());
        const auto less = edit([](CategoryRule& r) { r.daily_limit_sec = 900; r.checkin_every_sec = 300; });
        CHECK(!less.later && less.now.daily_limit_sec == 900 && less.now.checkin_every_sec == 300);
        CHECK(!edit([](CategoryRule& r) { r.daily_limit_sec = 0; r.checkin_every_sec = 0; }).later);
        const auto rarer = edit([](CategoryRule& r) { r.daily_limit_sec = 900; r.checkin_every_sec = 900; });
        CHECK(rarer.later && rarer.now.daily_limit_sec == 900 && rarer.now.checkin_every_sec == 600);
        const auto park = edit([](CategoryRule& r) { r.allow_off_duty = true; });
        CHECK(park.later && !park.now.allow_off_duty && park.later->to.allow_off_duty);
        CHECK(!edit([](CategoryRule& r) { r.rules.url = rule_match::sites_pattern({"youtube.com", "twitch.tv"}); }).later);
        CHECK(!edit([](CategoryRule& r) { r.rules.exe = "vlc.exe"; }).later);
        const auto except = edit([](CategoryRule& r) { r.rules.not_title = "Lecture"; });
        CHECK(except.later && except.now.rules.not_title.empty());
        CHECK(edit([](CategoryRule& r) { r.rules.url = rule_match::site_pattern("youtube.com/shorts"); }).later);
        CHECK(categories::deletes_later(yt, now));

        // A new limit can be undone for 10 minutes; one a rule never had is no loosening
        CategoryRule plain = yt;
        plain.daily_limit_sec = -1;
        CategoryRule fresh = categories::split_edit(&plain, yt, now, 4).now;
        CHECK(fresh.limit_since_s == now && categories::split_edit(nullptr, yt, now, 4).now.limit_since_s == now);
        CHECK(!categories::split_edit(&fresh, plain, now + 599, 4).later && categories::split_edit(&fresh, plain, now + 600, 4).later);
        CHECK(!categories::deletes_later(fresh, now + 599) && categories::deletes_later(fresh, now + 600) && categories::deletes_later(fresh, now - 1));
        CHECK(!categories::deletes_later(plain, now));
        // Lowering and raising it again does not make it new
        CHECK(categories::split_edit(&fresh, less.now, now + 60, 4).now.limit_since_s == now);

        // Stored, listed, applied when due and not before
        SqliteStore sdb;
        CHECK(sdb.open(":memory:", /*seed_if_empty=*/false));
        CHECK(sdb.upsert_category_rule(fresh) && sdb.list_category_rules().at(0).limit_since_s == now);
        CHECK(sdb.set_rule_change(*more.later) && sdb.set_rule_change(*park.later)); // the later one replaces it
        auto waiting = sdb.list_rule_changes();
        CHECK(waiting.size() == 1 && categories::same_rule(waiting[0].to, park.later->to) && waiting[0].due_s == at(day + 1, 4));
        CHECK(sdb.apply_rule_changes(at(day + 1, 4) - 1) == 0 && !sdb.list_category_rules().at(0).allow_off_duty);
        CHECK(sdb.apply_rule_changes(at(day + 1, 4)) == 1 && sdb.list_category_rules().at(0).allow_off_duty && sdb.list_rule_changes().empty());
        categories::RuleChange gone{yt, true, now + 5};
        CHECK(sdb.set_rule_change(gone) && sdb.clear_rule_change("yt") && sdb.apply_rule_changes(now + 5) == 0 && sdb.list_category_rules().size() == 1);
        CHECK(sdb.set_rule_change(gone) && sdb.apply_rule_changes(now + 5) == 1 && sdb.list_category_rules().empty());
        CHECK(sdb.set_rule_change(gone) && sdb.list_rule_changes().empty()); // of a rule that is gone

        AppSettings s = sdb.load_settings();
        CHECK(s.guard_off_at == 0 && s.day_off_at == 0);
        s.day_off_at = 11; s.tracking_off_at = 12; s.guard_off_at = 13; s.reopen_off_at = 5000000000;
        CHECK(sdb.save_settings(s));
        s = sdb.load_settings();
        CHECK(s.day_off_at == 11 && s.tracking_off_at == 12 && s.guard_off_at == 13 && s.reopen_off_at == 5000000000);
        s.quit_day = "d"; s.quit_hours = 1;
        CHECK(hour_quits_left(s, "d") == 1 && hour_quits_left(s, "d", kHourQuitsAtLimit) == 0 && hour_quits_left(s, "e", kHourQuitsAtLimit) == 1);
    }

    // Time that counts without input: added at once, taken out later while there are limits
    {
        const int64_t now = local_epoch_at(local_day_of(static_cast<int64_t>(std::time(nullptr))), 15 * 60), due = categories::looser_from(now, 4);
        MatchRules one, two, title;
        one.exe = "vlc.exe"; two.exe = "vlc.exe, Zoom.exe"; title = one; title.title = "Lecture"; title.not_title = "Break";
        const GuardTarget vlc = rule_match::activity_target("vlc.exe", "Film", ""), zoom = rule_match::activity_target("Zoom.exe", "Zoom", "");
        CHECK(!categories::CountIdle{}.matches(vlc) && categories::short_list({}) == "None");
        const auto both = categories::edit_count_idle({one, {}, 0}, two, true, now, 4);
        CHECK(both.due_s == 0 && both.matches(vlc) && both.matches(zoom));
        auto less = categories::edit_count_idle(both, one, true, now, 4);
        CHECK(less.due_s == due && less.matches(zoom) && less.edited().exe == "vlc.exe");
        CHECK(categories::edit_count_idle(less, one, true, now + 3600 * 24, 4).due_s == due); // it does not wait anew
        CHECK(categories::edit_count_idle(less, two, true, now, 4).due_s == 0);
        CHECK(categories::edit_count_idle(both, {}, true, now, 4).matches(vlc) && !categories::edit_count_idle(both, {}, false, now, 4).matches(vlc));
        // One swapped for another: the new one counts already
        MatchRules swapped; swapped.exe = "Zoom.exe";
        const auto swap = categories::edit_count_idle({one, {}, 0}, swapped, true, now, 4);
        CHECK(swap.due_s == due && swap.matches(vlc) && swap.matches(zoom));
        CHECK(categories::edit_count_idle({one, {}, 0}, title, true, now, 4).due_s == due); // an exception takes out too
        CHECK(categories::short_list(one) == "vlc.exe" && categories::short_list(two) == "vlc.exe and Zoom.exe");
        two.exe += ", a.exe, b.exe";
        CHECK(categories::short_list(two) == "vlc.exe, Zoom.exe and 2 more");

        SqliteStore sdb;
        CHECK(sdb.open(":memory:", /*seed_if_empty=*/false) && !sdb.load_count_idle().matches(vlc));
        CHECK(sdb.save_count_idle(less));
        auto back = sdb.load_count_idle();
        CHECK(back.due_s == due && categories::same_matches(back.now, less.now) && categories::same_matches(back.later, less.later));
        CHECK(sdb.save_count_idle({title, {}, 0}));
        back = sdb.load_count_idle();
        CHECK(back.due_s == 0 && categories::same_matches(back.now, title) && !rule_match::has_rules(back.later));
        CHECK(sdb.clear_all_user_data() && !rule_match::has_rules(sdb.load_count_idle().now));
    }

    // No second rule for what another rule matches already
    {
        std::vector<CategoryRule> rules = categories::default_rules();
        const auto hit = [&](const MatchRules& r, const std::string& id = {}, const std::vector<WindowTime>& seen = {}) {
            const categories::Clash c = categories::clash(rules, r, id, seen);
            return c.rule ? c.rule->id + " " + c.what : std::string();
        };
        const auto url = [](const std::string& p) { MatchRules r; r.url = p; return r; };
        const auto exe = [](const std::string& p) { MatchRules r; r.exe = p; return r; };
        CHECK(hit(url(rule_match::site_pattern("example.org"))).empty() && hit(exe("Balatro.exe")).empty());
        CHECK(hit(url(rule_match::site_pattern("twitch.tv"))) == "def_10_streaming twitch.tv");
        CHECK(hit(url(rule_match::site_pattern("youtube.com/feed"))).starts_with("def_10_streaming"));
        CHECK(!hit(url("^https://www\\.netflix\\.com/")).empty());
        CHECK(hit(exe("Balatro.exe, Discord.exe")) == "def_11_messaging Discord.exe");
        MatchRules wide = url(rule_match::site_pattern("facebook.com")); // over "facebook.com/reel"
        CHECK(hit(wide).starts_with("def_01_short_video"));
        wide.not_url = "facebook\\.com/reel";
        CHECK(hit(wide).empty());
        // A pattern with no plain reading is found out by what was used lately
        const std::vector<WindowTime> seen{{"chrome.exe", "Home", "https://www.twitch.tv/directory", 60}};
        CHECK(!hit(url("twi[t]ch\\.t.*")).empty()); // the other rule's own sites are tried too
        CHECK(hit(url("twi[t]ch\\.tv/dir.*")).empty() && !hit(url("twi[t]ch\\.tv/dir.*"), {}, seen).empty());
        // The starting rules overlap on purpose: they can be edited, but take in nothing more
        for (const CategoryRule& r : rules) CHECK(hit(r.rules, r.id, seen).empty());
        CHECK(!hit(url(rule_match::sites_pattern({"youtube.com", "tiktok.com"})), "def_01_short_video").empty());
    }

    // Combinations: every filled field has to match
    {
        const auto window = [](const char* app, const char* title, const char* url = "") { return rule_match::activity_target(app, title, url); };
        MatchRules mc;
        mc.exe = "MinecraftLauncher.exe";
        mc.all = {{"javaw.exe", "Minecraft", "", ""}};
        CHECK(rule_match::has_rules(mc) && rule_match::problem(mc).message.empty());
        const RuleMatch hit = rule_match::match(mc, window("javaw.exe", "Minecraft 1.21"));
        CHECK(hit.kind == MatchKind::Title && hit.text == "Minecraft" && rule_match::describe(hit.kind, "javaw.exe", hit.text) == "Window title \xE2\x80\x9CMinecraft\xE2\x80\x9D in javaw.exe");
        CHECK(!rule_match::match(mc, window("javaw.exe", "Eclipse")) && !rule_match::match(mc, window("chrome.exe", "Minecraft Wiki")));
        CHECK(rule_match::match(mc, window("MinecraftLauncher.exe", "")).kind == MatchKind::Exe); // the other fields still match alone
        CHECK(rule_match::matches_summary(mc) == "MinecraftLauncher.exe, javaw.exe with window title \xE2\x80\x9CMinecraft\xE2\x80\x9D");
        MatchRules alone; alone.all = mc.all;
        CHECK(categories::default_name(alone) == "Minecraft" && categories::default_name(mc) == "MinecraftLauncher");
        mc.not_title = "Server";
        CHECK(!rule_match::match(mc, window("javaw.exe", "Minecraft Server")) && rule_match::match(mc, window("javaw.exe", "Minecraft")));
        mc.not_title.clear();

        // An exe and a package are one app on two systems; a page and its title go together too
        MatchRules more;
        more.all = {{"javaw.exe", "Minecraft", "", "^com\\.mojang"}, {"", "Lecture", rule_match::site_pattern("youtube.com"), ""}};
        CHECK(rule_match::match(more, window("com.mojang.minecraftpe", "Minecraft")) && !rule_match::match(more, window("com.discord", "Minecraft")));
        CHECK(rule_match::match(more, window("browser", "Lecture 1", "https://www.youtube.com/watch?v=1")).kind == MatchKind::Title);
        CHECK(!rule_match::match(more, window("browser", "Cats", "https://www.youtube.com/watch?v=2")) && !rule_match::match(more, window("browser", "Lecture 1", "https://x.com/")));
        CHECK(rule_match::plain_matches(more).back() == "youtube.com with window title \xE2\x80\x9CLecture\xE2\x80\x9D");

        // One field is not a combination: told, and never matched meanwhile
        MatchRules half; half.all = {{"", "", "", ""}, {"javaw.exe", "", "", ""}};
        CHECK(!rule_match::match(half, window("javaw.exe", "Eclipse")));
        const RulesProblem p = rule_match::problem(half);
        CHECK(p.set == 1 && p.field == MatchKind::Title && p.message == "Combination: fill in at least two of these.");
        CHECK(rule_match::tidy(half).all.size() == 1 && !rule_match::has_rules(MatchRules{"", "", "", "", "", "", "", "", {{}}}));
        half.all[1].title = "(";
        CHECK(rule_match::problem(half).set == 1 && rule_match::problem(half).message == "Window titles: a parenthesis is not closed.");
        half.all[1] = {"javaw", "Minecraft", "", ""};
        CHECK(rule_match::problem(half).field == MatchKind::Exe && rule_match::problem(half).set == 1);

        // A block may name a browser in one, which it may not on its own
        MatchRules allowed; allowed.all = {{"chrome.exe", "Physics", "", ""}};
        CHECK(rule_match::allowed_problem(allowed).message.empty());
        CHECK(rule_match::match_allowed(allowed, window("chrome.exe", "Physics - Wikipedia")) && !rule_match::match_allowed(allowed, window("chrome.exe", "Cats")));

        // Looser or not, for limits that wait
        MatchRules wide = mc, narrow = mc, exe_only;
        wide.all[0].title = "Minecraft|Eclipse";
        narrow.all[0].url = "x";
        exe_only.exe = "javaw.exe, MinecraftLauncher.exe";
        CHECK(rule_match::covers(mc, mc) && rule_match::covers(wide, mc) && !rule_match::covers(mc, wide) && !rule_match::covers(narrow, mc));
        CHECK(rule_match::covers(exe_only, mc) && !rule_match::covers(mc, exe_only) && !rule_match::covers(MatchRules{"MinecraftLauncher.exe"}, mc));

        // Stored with rules, blocks, waiting changes, the idle list and the running session
        CHECK(rule_match::all_from_text(rule_match::all_to_text(more.all)) == more.all && rule_match::all_from_text("").empty());
        SqliteStore sdb;
        CHECK(sdb.open(":memory:", /*seed_if_empty=*/false));
        CategoryRule rule{"mc", mc, "Fun", LifeBucket::Fun, 1, "Minecraft", 3600};
        rule.limit_since_s = 77;
        CHECK(sdb.upsert_category_rule(rule) && sdb.list_category_rules().at(0).rules == mc && sdb.list_category_rules().at(0).limit_since_s == 77);
        CHECK(sdb.set_rule_change({rule, false, 5}) && sdb.list_rule_changes().at(0).to.rules == mc);
        CHECK(sdb.save_count_idle({more, {}, 0}) && sdb.load_count_idle().now == more);
        TaskBlock t{};
        t.id = "b"; t.title = "Essay"; t.allowed = allowed; t.due_day = "2027-01-02"; t.steps = "two";
        CHECK(sdb.upsert_task(t));
        const auto back = sdb.get_task("b");
        CHECK(back && back->allowed == allowed && back->due_day == "2027-01-02" && back->steps == "two");
        SchedulerEngine one(sdb);
        CHECK(one.start_task("b", false, 1000000));
        one.save_session(1000000, true);
        SchedulerEngine two(sdb);
        CHECK(two.restore_session(1000010) && two.session().allowed == allowed);

        // Another rule may not take part of it
        std::vector<CategoryRule> rules{rule};
        MatchRules second; second.all = {{"javaw.exe", "Minecraft", "", ""}};
        CHECK(categories::clash(rules, second, "", {}).rule && !categories::clash(rules, MatchRules{"javaw.exe"}, "mc", {}).rule);
        second.all[0].title = "Eclipse";
        CHECK(!categories::clash(rules, second, "", {}).rule);
    }

    // A rule for a browser itself takes what no rule for a page does
    {
        const auto page = [](const char* title, const char* url) { return rule_match::activity_target("zen.exe", title, url); };
        const GuardTarget x = page("Home / X", "https://x.com/home"), wiki = page("Heat", "https://en.wikipedia.org/wiki/Heat"), tab = page("Zen Browser", "");
        CategoryRule zen{"zen", MatchRules{"zen.exe"}, "Hobby", LifeBucket::Hobby, 1, "Zen"};
        CategoryRule xs{"x", {}, categories::kDrift, LifeBucket::Fun, 2, "X", 900};
        xs.rules.url = rule_match::site_pattern("x.com");
        CategoryRule lectures{"lec", {}, "Work", LifeBucket::Work, 3, "Lectures"};
        lectures.rules.title = "Lecture";
        for (const auto& rules : {std::vector<CategoryRule>{zen, xs, lectures}, std::vector<CategoryRule>{xs, lectures, zen}}) {
            CHECK(rule_match::first_rule(rules, x)->id == "x" && rule_match::first_rule(rules, wiki)->id == "zen" && rule_match::first_rule(rules, tab)->id == "zen");
            CHECK(rule_match::first_rule(rules, page("Lecture 2", "https://ocw.mit.edu/2"))->id == "lec" && rule_match::first_rule(rules, page("Lecture 2 \xE2\x80\x94 Zen Browser", ""))->id == "lec");
            CHECK(rule_match::find(rules, x)->service.id == "x" && !rule_match::find(rules, wiki));
            CHECK(ActivityTracker::classify("zen.exe", "Heat", "en.wikipedia.org", "", false, rules).category == "Hobby");
        }
        // Both can be made, in either order, but no second rule for the browser or the site
        const std::vector<WindowTime> seen{{"zen.exe", "Home / X", "https://x.com/home", 600}, {"zen.exe", "Heat", "https://en.wikipedia.org/wiki/Heat", 300}};
        CHECK(!categories::clash({xs}, zen.rules, "", seen).rule && !categories::clash({zen}, xs.rules, "", seen).rule);
        CHECK(categories::clash({zen}, MatchRules{"zen.exe"}, "", seen).rule && categories::clash({xs, zen}, xs.rules, "", seen).rule);
        MatchRules named; named.all = {{"zen.exe", "Heat", "", ""}};
        CategoryRule heat{"heat", named, "Work", LifeBucket::Work, 4, "Heat"};
        CHECK(!categories::clash({heat}, zen.rules, "", seen).rule && rule_match::first_rule({zen, heat}, wiki)->id == "heat");
        // What its preview counts
        CHECK(rule_match::preview(zen.rules, categories::left_to({xs, zen}, zen.rules, "zen", seen), 4).total_seconds == 300);
        CHECK(rule_match::preview(xs.rules, categories::left_to({xs, zen}, xs.rules, "x", seen), 4).total_seconds == 600);
        // A rule that names both the browser and a site is about the site there
        MatchRules both{"zen.exe"}; both.url = xs.rules.url;
        CHECK(rule_match::match(both, x).kind == MatchKind::Url && rule_match::match(both, wiki).kind == MatchKind::Exe);
        // Other apps: still the first rule that matches
        const CategoryRule code{"code", MatchRules{"Code.exe"}, "Work", LifeBucket::Work, 1, "Code"};
        CHECK(rule_match::first_rule({code, lectures}, rule_match::activity_target("Code.exe", "Lecture.md", ""))->id == "code");
        // Android records the browser as its package
        MatchRules pkg; pkg.package = "^app\\.zen$";
        const CategoryRule phone{"phone", pkg, "Fun", LifeBucket::Fun, 1, "Phone browser"};
        CHECK(rule_match::first_rule({phone, xs}, rule_match::activity_target("app.zen", "Home / X", "https://x.com/home"))->id == "x");
        CHECK(rule_match::first_rule({phone, xs}, GuardTarget{"browser", "Home / X", "x.com", "https://x.com/home", "app.zen"})->id == "x");

        // A limit on the browser also counts pages whose rule has none, and is no way around for new ones
        zen.daily_limit_sec = 1200;
        CHECK(rule_match::find({lectures, zen}, page("Lecture 2", "https://ocw.mit.edu/2"))->service.id == "zen" && rule_match::find({zen, xs}, x)->service.id == "x");
        CHECK(categories::clash({zen}, xs.rules, "", seen).rule);
        const auto judged = [&](const std::vector<CategoryRule>& rules, const GuardTarget& t, const ActiveSession& s, int64_t zen_used) {
            return GuardEngine::evaluate(t, s, rules, {{"zen", zen_used}}, DecisionCache{}, false, nullptr);
        };
        const GuardTarget lecture = page("Lecture 2", "https://ocw.mit.edu/2");
        const auto over = judged({lectures, zen}, lecture, {}, 1200);
        CHECK(over.verdict == GuardVerdict::Block && GuardEngine::decided_by_app_rule(over, {lectures, zen}, lecture)); // no tab can show it

        // In a block: no whole browser is let through or blocked for a page with its own rule
        ActiveSession focus{};
        focus.active = focus.running = true;
        focus.task_id = "t"; focus.title = "Essay"; focus.strictness = Strictness::L2_Focused; focus.bucket = LifeBucket::Work;
        zen.daily_limit_sec = -1;
        for (const char* kind : {"Work", "System"}) {
            zen.category = kind; zen.bucket = LifeBucket::Work;
            CHECK(judged({zen}, wiki, focus, 0).needs_ai_check && !judged({zen, lectures}, lecture, focus, 0).needs_ai_check);
        }
        zen.category = categories::kDrift;
        CHECK(judged({zen, lectures}, wiki, focus, 0).source == "tier0-drift" && judged({zen, lectures}, lecture, focus, 0).verdict == GuardVerdict::Allow);
        lectures.daily_limit_sec = 3600;
        CHECK(judged({zen, lectures}, lecture, focus, 0).source != "tier0-drift");
    }

    // Two browsers that report at once
    {
        const ProcessKey zen{10, 1}, edge{20, 2};
        TabReports tabs(45);
        tabs.add(zen, {"https://x.com/home", "x.com", "Home / X", 100, 0});
        tabs.add(edge, {"http://127.0.0.1:56111/", "127.0.0.1", "Test page", 101, -1});
        const TabReport* t = tabs.shown(zen, "(1) Home / X \xE2\x80\x94 Zen Browser", 104);
        CHECK(t && t->domain == "x.com" && t->audible == 0);
        CHECK(!tabs.shown(edge, "Home / X - Microsoft Edge", 104) && tabs.shown(edge, "Test page - Microsoft Edge", 104));
        CHECK(!tabs.shown(zen, "Add-ons Manager \xE2\x80\x94 Zen Browser", 104) && !tabs.shown(ProcessKey{10, 9}, "Home / X", 104)); // its id used again
        CHECK(tabs.shown(zen, "Home / X", 145) && !tabs.shown(zen, "Home / X", 146) && tabs.any(146) && !tabs.any(147));
        tabs.add(zen, {"https://claude.ai/new", "claude.ai", "New chat", 110, 0}); // another tab in front
        CHECK(!tabs.shown(zen, "Home / X", 110) && tabs.shown(zen, "New chat", 110));
        tabs.add({}, {"https://github.com/", "github.com", "GitHub", 111, -1}); // the sender was not found out
        CHECK(tabs.shown(zen, "GitHub", 111) && tabs.shown(zen, "New chat", 111));
        tabs.clear();
        CHECK(!tabs.any(111));
    }

    // The program inside a terminal
    {
        using terminals::Process;
        const std::string both = "claude.exe in alacritty.exe";
        CHECK(rule_match::app_label("claude.exe", "alacritty.exe") == both && rule_match::app_label("claude.exe", "") == "claude.exe" && rule_match::app_label("", "alacritty.exe") == "alacritty.exe");
        CHECK(rule_match::split_app(both) == (std::pair<std::string, std::string>{"claude.exe", "alacritty.exe"}));
        CHECK(rule_match::split_app("Code.exe").second.empty() && rule_match::split_app("com.discord").first == "com.discord");
        const GuardTarget claude = rule_match::activity_target(both, "Essay", ""), prompt = rule_match::activity_target("alacritty.exe", "pwsh", "");
        CHECK(claude.app_exe == "claude.exe" && claude.terminal == "alacritty.exe" && claude.package.empty() && rule_match::activity_app(claude) == both);

        // The terminal's rule is the default, whichever is newer; one that names the program is the exception
        CategoryRule term{"term", MatchRules{"alacritty.exe"}, "System", LifeBucket::Work, 1, "Terminal"};
        CategoryRule code{"code", MatchRules{"claude.exe"}, "Work", LifeBucket::Work, 2, "Claude Code"};
        const std::vector<CategoryRule> rules{term, code};
        const auto cat = [&](const std::vector<CategoryRule>& r, const std::string& app) { return ActivityTracker::classify(app, "", "", "", false, r).category; };
        CHECK(cat(rules, both) == "Work" && cat(rules, "alacritty.exe") == "System" && cat(rules, "nvim.exe in alacritty.exe") == "System");
        CHECK(cat({term}, both) == "System" && cat({code}, "alacritty.exe") == "Uncategorized");
        CategoryRule except = term; except.rules.not_exe = "claude.exe";
        CHECK(cat({except}, both) == "Uncategorized" && cat({except}, "alacritty.exe") == "System");
        CategoryRule combo = code; combo.rules = {}; combo.rules.all = {{"claude.exe", "Essay", "", ""}};
        CHECK(rule_match::first_rule({term, combo}, claude)->id == "code" && rule_match::first_rule({term, combo}, prompt)->id == "term");

        // Limits: the exception does not get out of a limit on the terminal
        term.daily_limit_sec = 600;
        CHECK(rule_match::find({term, code}, claude)->service.id == "term" && rule_match::find({code, term}, claude)->service.id == "term");
        code.daily_limit_sec = 1200;
        CHECK(rule_match::find({term, code}, claude)->service.id == "code" && rule_match::find({term, code}, prompt)->service.id == "term");
        const std::vector<WindowTime> seen{{both, "Essay", "", 900}, {"alacritty.exe", "pwsh", "", 60}};
        CHECK(categories::clash({term}, code.rules, "", seen).rule);
        term.daily_limit_sec = -1;
        CHECK(!categories::clash({term}, code.rules, "", seen).rule && !categories::clash({code}, term.rules, "", seen).rule);
        CHECK(categories::clash({term}, MatchRules{"alacritty.exe"}, "", seen).rule);

        // Lists: both names are suggested, and a click names the program
        const auto apps = rule_match::recent_apps(seen);
        CHECK(apps.size() == 2 && apps[0].app == "alacritty.exe" && apps[0].seconds == 960 && apps[1].app == "claude.exe" && apps[1].seconds == 900);
        CHECK(rule_match::rules_for_activity(both, false).exe == "claude.exe" && rule_match::names_activity(code.rules, both, false) && !rule_match::names_activity(term.rules, both, false));
        CHECK(categories::coverage({term, code}, claude, {}).starts_with("counts toward Claude Code"));

        // A block that allows or opened the terminal allows what runs in it
        CHECK(rule_match::match_allowed(MatchRules{"alacritty.exe"}, claude) && rule_match::match_allowed(MatchRules{"claude.exe"}, claude) && !rule_match::match_allowed(MatchRules{"claude.exe"}, prompt));

        SqliteStore sdb;
        CHECK(sdb.open(":memory:", /*seed_if_empty=*/false) && sdb.upsert_category_rule(rules[0]) && sdb.upsert_category_rule(rules[1]));
        const int64_t noon = local_epoch_at(local_day_of(static_cast<int64_t>(std::time(nullptr))), 12 * 60);
        ActivityEvent ev{0, SqliteStore::compute_day_bucket(noon, 4), noon, noon + 600, both, "Essay", "", "", "Work", LifeBucket::Work, false};
        CHECK(sdb.upsert_activity_event(ev));
        const auto usage = categories::usage(sdb.list_window_totals({ev.day_bucket}), nullptr, sdb.list_category_rules());
        CHECK(usage.seconds_by_rule.at("code") == 600 && usage.seconds_by_rule.count("term") == 0);

        // Finding it: alacritty > pwsh > claude, with what claude itself started left alone
        const terminals::Lists lists{"alacritty.exe, WindowsTerminal.exe", "pwsh.exe, cmd.exe"};
        std::unordered_map<uint32_t, terminals::Facts> facts;
        std::vector<Process> all;
        const auto add = [&](uint32_t pid, uint32_t parent, const char* exe, int64_t started, bool console = true) {
            all.push_back({pid, parent, exe});
            facts[pid] = {started, console};
        };
        const auto look = [&](uint32_t pid) {
            return terminals::sessions(all, pid, lists, [&](uint32_t p) { const auto it = facts.find(p); return it != facts.end() ? it->second : terminals::Facts{}; });
        };
        add(1, 0, "explorer.exe", 10, false);
        add(2, 1, "alacritty.exe", 100, false);
        add(3, 2, "conhost.exe", 100);
        add(4, 2, "pwsh.exe", 101);
        CHECK(look(2).size() == 1 && terminals::program_in_front(look(2), 900).empty() && terminals::preview(look(2)) == "No program running");
        add(5, 4, "claude.exe", 200);
        add(6, 5, "cmd.exe", 300);
        add(7, 6, "git.exe", 301);
        CHECK(terminals::program_in_front(look(2), 900) == "claude.exe" && terminals::preview(look(2)) == "claude.exe");
        CHECK(terminals::program_in_front(look(2), 200 + terminals::kMinRunSec - 1).empty() && terminals::program_in_front(look(2), 200 + terminals::kMinRunSec) == "claude.exe");
        add(8, 4, "Code.exe", 400, false);   // opened from the prompt, in a window of its own
        add(9, 4, "stray.exe", 50);          // older than its parent: the id was used again
        CHECK(terminals::program_in_front(look(2), 900) == "claude.exe");
        CHECK(look(99).empty() && terminals::program_in_front({}, 900).empty());
        // Tabs: only when all of them run the same
        add(20, 1, "WindowsTerminal.exe", 100, false);
        add(21, 20, "OpenConsole.exe", 100);
        add(22, 20, "pwsh.exe", 101);
        add(23, 22, "cmd.exe", 102);         // a shell started from a shell
        add(24, 23, "claude.exe", 103);
        CHECK(terminals::program_in_front(look(20), 900) == "claude.exe");
        add(25, 20, "cmd.exe", 110);
        CHECK(terminals::program_in_front(look(20), 900).empty() && terminals::preview(look(20)) == "claude.exe, cmd.exe");
        add(26, 25, "claude.exe", 111);
        CHECK(terminals::program_in_front(look(20), 900) == "claude.exe" && terminals::preview(look(20)) == "claude.exe");
        add(27, 20, "nu.exe", 120);          // not listed as a shell: it shows by name
        CHECK(terminals::preview(look(20)) == "claude.exe, nu.exe");

        // The two lists, and changes to them that a limit holds back
        CHECK(terminals::from_text("").now == terminals::Lists{} && terminals::lists_name("Alacritty.exe, x.exe", "alacritty.EXE") && !terminals::lists_name("x.exe", "ax.exe"));
        CHECK(terminals::problem("alacritty").size() > 0 && terminals::problem("alacritty.exe, ").empty() && terminals::problem("").empty());
        const terminals::Config start{{"alacritty.exe", "pwsh.exe"}, {}, 0};
        const int64_t due = categories::looser_from(noon, 4);
        std::string why;
        code.daily_limit_sec = -1;
        CHECK(terminals::edit(start, {"", "pwsh.exe"}, {code}, seen, noon, 4, &why).due_s == 0 && why.empty()); // no limit
        code.daily_limit_sec = 1200;
        const auto more = terminals::edit(start, {"alacritty.exe,WindowsTerminal.exe, ALACRITTY.exe", "pwsh.exe, nu.exe"}, {code}, seen, noon, 4, &why);
        CHECK(more.due_s == 0 && why.empty() && more.now == (terminals::Lists{"alacritty.exe, WindowsTerminal.exe", "pwsh.exe, nu.exe"}));
        const auto gone = terminals::edit(start, {"wezterm-gui.exe", "pwsh.exe"}, {code}, seen, noon, 4, &why);
        CHECK(gone.due_s == due && why == "claude.exe" && gone.now.terminals == "alacritty.exe, wezterm-gui.exe" && gone.edited().terminals == "wezterm-gui.exe");
        CHECK(terminals::edit(gone, gone.later, {code}, seen, noon + 86400, 4).due_s == due); // it does not wait anew
        CHECK(terminals::edit(gone, start.now, {code}, seen, noon, 4).due_s == 0);            // taken back
        CHECK(terminals::edit(start, {"alacritty.exe", ""}, {code}, seen, noon, 4).due_s == due);
        const auto hidden = terminals::edit(start, {"alacritty.exe", "pwsh.exe, claude.exe, nu.exe"}, {code}, seen, noon, 4, &why);
        CHECK(hidden.due_s == due && why == "claude.exe" && hidden.now.shells == "pwsh.exe, nu.exe");
        CHECK(terminals::edit(start, {"", "pwsh.exe"}, {code}, {}, noon, 4).due_s == 0); // it never ran in there
        for (const auto& c : {start, gone}) {
            const auto again = terminals::from_text(terminals::to_text(c));
            CHECK(again.now == c.now && again.due_s == c.due_s && (c.due_s == 0 || again.later == c.later));
        }
        CHECK(terminals::from_text(terminals::to_text({{"", ""}, {}, 0})).now == (terminals::Lists{"", ""})); // emptied stays empty
    }

    // Work needed for a free Park & Close is added up over the day
    {
        SqliteStore sdb;
        CHECK(sdb.open(":memory:", /*seed_if_empty=*/false));
        SessionLog log{};
        log.day_bucket = "2026-12-29"; log.title = "Essay"; log.bucket = LifeBucket::Work; log.duration_sec = 500; log.started_epoch_s = 1000; log.ended_epoch_s = 1500;
        CHECK(sdb.add_session_log(log) && sdb.add_session_log(log));
        log.bucket = LifeBucket::Fun;
        CHECK(sdb.add_session_log(log) && sdb.days_off("2026-12-29").work_sec_today == 1000 && sdb.days_off("2026-12-30").work_sec_today == 0);
    }

    // A changed description has the task judged again, except what an appeal allowed
    {
        SqliteStore sdb;
        CHECK(sdb.open(":memory:", /*seed_if_empty=*/false));
        DecisionCache cache;
        cache.put(GuardEntry{"Essay", "a.example", GuardVerdict::Block, 0.9f, "decision-2", "distraction", false}, &sdb);
        cache.put(GuardEntry{"Physics", "a.example", GuardVerdict::Block, 0.9f, "decision-2", "distraction", false}, &sdb);
        cache.pin_allow("Essay", "b.example", "helium", 0.94f, &sdb);
        cache.forget_context("ESSAY", &sdb);
        DecisionCache again;
        again.load_from_store(sdb);
        for (const DecisionCache* c : {&cache, &again}) {
            CHECK(!c->lookup("Essay", "a.example") && c->lookup("Essay", "b.example") && c->lookup("Physics", "a.example"));
            CHECK(c->list_entries().size() == 2);
        }
    }

    // A block started by accident is cancelled: nothing is completed or logged, and its reminder still comes
    {
        SqliteStore sdb;
        CHECK(sdb.open(":memory:", /*seed_if_empty=*/false));
        const int64_t day = local_day_of(static_cast<int64_t>(std::time(nullptr)));
        const int64_t t0 = local_epoch_at(day, 12 * 60), due = local_epoch_at(day, 15 * 60);
        TaskBlock a{};
        a.id = "t_a"; a.title = "Essay"; a.duration_minutes = 50; a.strictness = Strictness::L3_Lockdown;
        a.start_date = day_key(day); a.start_time = "15:00";
        CHECK(sdb.upsert_task(a));
        const auto reminds = [&](SchedulerEngine& e, int64_t at) { return e.tick(1, at).fired_reminders.size(); };
        {
            SchedulerEngine s(sdb);
            CHECK(!s.cancel_active(t0)); // nothing runs
            CHECK(s.start_task("t_a", false, t0));
            for (int i = 1; i <= 59; ++i) s.tick(1, t0 + i);
            s.save_session(t0 + 59, /*force=*/true);
        }
        {
            SchedulerEngine s(sdb); // also after a restart
            CHECK(s.restore_session(t0 + 60) && session_can_cancel(s.session()));
            CHECK(s.cancel_active(t0 + 60) && !s.session().active);
            CHECK(!sdb.get_task("t_a")->active && !sdb.get_task("t_a")->completed && sdb.list_session_logs({}).empty());
            CHECK(reminds(s, due) == 1);
            // Started at its time and cancelled: that start has passed and is not told again
            CHECK(s.start_task("t_a", false, due + 5) && s.cancel_active(due + 10) && reminds(s, due + 11) == 0);
            // A strict block runs on after its first minute
            CHECK(s.start_task("t_a", false, due + 20));
            s.session().elapsed_seconds = 60;
            CHECK(!s.cancel_active(due + 80) && s.session().active);
            s.stop_active(due + 80, false);
            // A Gentle one can go at any time; what it ran still counts
            CHECK(s.start_ad_hoc("Show", "", "", LifeBucket::Fun, Strictness::L1_Gentle, 25, PadConfig{}, false, due + 100, "shelf"));
            s.session().elapsed_seconds = 600;
            CHECK(s.cancel_active(due + 700) && !s.session().active);
            const auto logs = sdb.list_session_logs({});
            CHECK(logs.size() == 1 && logs[0].duration_sec == 600 && !logs[0].completed);
            // At 00:00 it is finished or extended, not cancelled
            CHECK(s.start_ad_hoc("Show", "", "", LifeBucket::Fun, Strictness::L1_Gentle, 5, PadConfig{}, false, due + 800, "shelf"));
            s.tick(300, due + 1100);
            CHECK(s.session().soft_ended && !s.cancel_active(due + 1100));
        }
    }

    // A restart continues the block with the time it had left
    {
        SqliteStore sdb;
        CHECK(sdb.open(":memory:", /*seed_if_empty=*/false));
        TaskBlock tb{};
        tb.id = "t_run"; tb.title = "Say \"hi\" \\ \xC3\xA9"; tb.duration_minutes = 50;
        tb.strictness = Strictness::L3_Lockdown; tb.bucket = LifeBucket::Hobby;
        tb.description = "Two \"lines\"\nof it";
        tb.allowed.exe = "Code.exe"; tb.allowed.not_url = "^https://a\\.b/";
        tb.pad.seed = "PAD-1234"; tb.pad.min_hz = 250.0f;
        CHECK(sdb.upsert_task(tb));
        const int64_t t0 = local_epoch_at(local_day_of(static_cast<int64_t>(std::time(nullptr))), 12 * 60);
        SchedulerEngine a(sdb);
        CHECK(a.start_task("t_run", false, t0));
        for (int i = 1; i <= 600; ++i) a.tick(1, t0 + i);
        a.save_session(t0 + 600, /*force=*/true);
        {
            SchedulerEngine b(sdb);
            CHECK(b.restore_session(t0 + 660)); // closed for a minute: the end stays where it was, the minute is not counted
            const ActiveSession& s = b.session();
            CHECK(s.running && s.remaining_seconds == 2340 && s.elapsed_seconds == 600 && s.total_seconds == 3000);
            CHECK(s.title == tb.title && s.context_cluster == a.session().context_cluster);
            CHECK(s.description == tb.description && sdb.get_task("t_run")->description == tb.description);
            CHECK(s.strictness == Strictness::L3_Lockdown && s.bucket == LifeBucket::Hobby && s.allowed == tb.allowed);
            CHECK(s.started_epoch_s == t0 && s.pad.seed == "PAD-1234" && s.pad.min_hz == 250.0f);
            // Only the clock moved: nothing to write until it is forced
            b.tick(1, t0 + 661);
            b.save_session(t0 + 661);
            SchedulerEngine c(sdb);
            CHECK(c.restore_session(t0 + 662) && c.session().remaining_seconds == 2338);
        }
        {
            SchedulerEngine b(sdb); // closed past its end, into the next day: at 00:00, until it is answered
            CHECK(b.restore_session(t0 + 90000) && b.session().soft_ended && b.session().ended_epoch_s == t0 + 3000);
            b.save_session(t0 + 90000);
            SchedulerEngine c(sdb);
            CHECK(c.restore_session(t0 + 90100) && c.session().soft_ended && c.session().ended_epoch_s == t0 + 3000);
            c.complete_active(t0 + 90200);
            c.save_session(t0 + 90200);
            const auto logs = sdb.list_session_logs({});
            CHECK(logs.size() == 1 && logs[0].completed && logs[0].duration_sec == 600 && logs[0].ended_epoch_s == t0 + 3000);
            CHECK(logs[0].day_bucket == c.day_bucket(t0) && !sdb.get_task("t_run")->active && sdb.load_session_state().empty());
        }
        {
            SchedulerEngine b(sdb); // active without a saved session (an older version): ended, not started afresh
            CHECK(sdb.set_active_task("t_run"));
            CHECK(!b.restore_session(t0 + 2000) && !sdb.get_task("t_run")->active);
            // Sessions that are not blocks continue too
            CHECK(b.start_ad_hoc("Quick", "", "", LifeBucket::Fun, Strictness::L1_Gentle, 10, PadConfig{}, false, t0, "habit", "After Block"));
            b.tick(30, t0 + 30);
            b.save_session(t0 + 30);
            SchedulerEngine c(sdb);
            CHECK(c.restore_session(t0 + 40) && c.session().remaining_seconds == 560 && c.session().elapsed_seconds == 30);
            CHECK(c.session().source_kind == "habit" && c.session().habit_anchor == "After Block");
            c.stop_active(t0 + 50, false);
            c.save_session(t0 + 50);
            CHECK(sdb.load_session_state().empty());
        }
    }

    // Planning: quick entries, what waits, what is next, free slots, and time checks
    {
        const int64_t mon = days_from_civil(2026, 12, 28); // a Monday
        const auto q = [&](const char* s) { const QuickEntry e = parse_quick_entry(s, mon); return e.title + "|" + e.due_day; };
        CHECK(q("Finish lab report by Friday") == "Finish lab report|2027-01-01");
        CHECK(q(" Pay rent due tomorrow ") == "Pay rent|2026-12-29");
        CHECK(q("Essay BY mon") == "Essay|2026-12-28");
        CHECK(q("Stand by me") == "Stand by me|" && q("by Friday") == "by Friday|" && q("Call mum Friday") == "Call mum Friday|");
        CHECK(q("Read") == "Read|" && q("") == "|" && q("Pass by  today") == "Pass|2026-12-28");
        CHECK(due_label("2026-12-27", mon) == "Overdue" && due_label("2026-12-28", mon) == "Due today" && due_label("", mon).empty());
        CHECK(due_label("2026-12-29", mon) == "Due tomorrow" && due_label("2027-01-01", mon) == "Due " + short_date(mon + 4, mon));
        CHECK(first_step(" Start for 5 minutes ").empty() && first_step(" Open it ") == "Open it");

        SqliteStore pdb;
        CHECK(pdb.open(":memory:", /*seed_if_empty=*/false));
        SchedulerEngine s(pdb);
        Planner p(pdb, s);
        const auto at = [&](int64_t day, int h, int m = 0) { return local_epoch_at(day, h * 60 + m); };
        const auto add = [&](const char* id, int64_t day, const char* start, LifeBucket b = LifeBucket::Work, bool daily = false) {
            TaskBlock t{};
            t.id = id; t.title = id; t.start_date = day_key(day); t.start_time = start; t.duration_minutes = 30; t.bucket = b;
            t.tiny_action = "Open"; t.strictness = Strictness::L1_Gentle;
            if (daily) t.repeat = RepeatRule::daily();
            return pdb.upsert_task(t);
        };
        const auto ids = [&](int64_t now) { std::string o; for (const auto& w : p.waiting(now)) o += w.title + " "; return o; };
        CHECK(p.waiting(at(mon, 9)).empty() && !p.next(at(mon, 9)));
        CHECK(add("old", mon - 3, "10:00") && add("yday", mon - 1, "18:00") && add("late", mon, "02:00")); // 02:00 is still Sunday
        CHECK(add("fun", mon - 1, "20:00", LifeBucket::Fun) && add("gym", mon - 9, "17:00", LifeBucket::Work, true));
        const std::string soon = p.add("soon", "Open", day_key(mon + 3)), any = p.add("any", "Open", "");
        CHECK(!soon.empty() && !p.add("urgent", "Open", day_key(mon)).empty());
        CHECK(ids(at(mon, 9)) == "urgent late yday old soon any fun ");
        CHECK(p.waiting(at(mon, 9))[1].note == "From yesterday" && p.waiting(at(mon, 9))[0].note == "Due today");
        CHECK(ids(at(mon, 1)).find("late") == std::string::npos); // before the reset it is tonight's
        CHECK(p.next(at(mon, 9))->item.title == "urgent");
        CHECK(add("physics", mon, "08:00") && p.next(at(mon, 9))->missed && p.next(at(mon, 9))->item.id == "physics");

        // A picked shelf item becomes a block with its due day, an old block moves, both keep their step
        const auto w = p.waiting(at(mon, 9));
        const std::string t1 = p.schedule(w[0], at(mon, 9, 5), 45, PadConfig{});
        const auto b1 = pdb.get_task(t1);
        {   // Every new thing gets notes of its own, in the user's tuning
            PadConfig mine{};
            mine.timbre = PadTimbre::Glass; mine.min_hz = 300.0f; mine.note_count = 5;
            std::unordered_set<std::string> todo, shelf;
            SqliteStore sdb;
            CHECK(sdb.open(":memory:", /*seed_if_empty=*/false));
            SchedulerEngine ss(sdb);
            Planner sp(sdb, ss);
            for (int i = 0; i < 12; ++i) {
                PlanItem it{};
                it.id = sp.add("Thing", "Open", "");
                it.title = "Thing"; it.step = "Open";
                const auto t = sdb.get_task(sp.schedule(it, at(mon, 9), 25, mine));
                CHECK(t && t->pad.timbre == PadTimbre::Glass && t->pad.min_hz == 300.0f && t->pad.note_count == 5);
                if (t) todo.insert(t->pad.seed);
                CHECK(ss.start_ad_hoc("Show", "", "", LifeBucket::Fun, Strictness::L1_Gentle, 25, mine, false, at(mon, 9), "shelf") && ss.session().pad.note_count == 5);
                shelf.insert(ss.session().pad.seed);
            }
            CHECK(todo.size() > 8 && shelf.size() > 8);
            // A habit and a block that exists keep the sound they have
            mine.seed = "PAD-1234";
            CHECK(ss.start_ad_hoc("Habit", "", "", LifeBucket::Work, Strictness::L1_Gentle, 5, mine, false, at(mon, 9), "habit") && ss.session().pad.seed == "PAD-1234");
            const std::string was = b1 ? b1->pad.seed : "";
            CHECK(p.schedule({t1, true, "x", "Open"}, at(mon, 9, 5), 45, mine) == t1 && pdb.get_task(t1)->pad.seed == was);
        }
        CHECK(b1 && b1->start_time == "09:05" && b1->start_date == day_key(mon) && b1->end_time == "09:50" && b1->due_day == day_key(mon));
        CHECK(b1->tiny_action == "Open" && b1->strictness == Strictness::L2_Focused && ids(at(mon, 9)) == "late yday old soon any fun ");
        CHECK(p.schedule(w[2], at(mon, 11), 25, PadConfig{}) == "yday" && pdb.get_task("yday")->start_time == "11:00");
        CHECK(ids(at(mon, 9)) == "late old soon any fun " && p.schedule({"gym", true}, at(mon, 9), 25, PadConfig{}).empty());
        // Not finished today: it waits again tomorrow, without anything being pressed
        CHECK(ids(at(mon + 1, 9)).find("yday") != std::string::npos && ids(at(mon + 1, 9)).find("urgent") == 0);

        CHECK(p.set_step(p.waiting(at(mon, 9))[3], "Write it") && p.waiting(at(mon, 9))[3].step == "Write it");
        const auto free = Planner::slots({25, 45, 15}, at(mon, 9, 2), {{at(mon, 9, 20), at(mon, 10)}, {at(mon, 11, 30), at(mon, 12)}});
        CHECK(free == (std::vector<int64_t>{at(mon, 10, 10), at(mon, 10, 45), at(mon, 12, 10)}));

        // Within the task hours, else the next day; hours may end after midnight
        CHECK(Planner::slots({25, 25}, at(mon, 2), {}) == (std::vector<int64_t>{at(mon, 9), at(mon, 9, 35)}));
        CHECK(Planner::slots({25, 25}, at(mon, 21, 20), {}) == (std::vector<int64_t>{at(mon, 21, 20), at(mon + 1, 9)}));
        CHECK(Planner::slots({60}, at(mon, 21, 20), {{at(mon + 1, 9), at(mon + 1, 10)}}) == (std::vector<int64_t>{at(mon + 1, 10, 10)}));
        CHECK(Planner::slots({25}, at(mon, 1), {}, {14 * 60, 2 * 60}) == (std::vector<int64_t>{at(mon, 1)}));
        CHECK(Planner::slots({25}, at(mon, 3), {}, {14 * 60, 2 * 60}) == (std::vector<int64_t>{at(mon, 14)}));
        CHECK(Planner::slots({90}, at(mon, 3), {}, {9 * 60, 10 * 60}) == (std::vector<int64_t>{at(mon, 9)})); // longer than the hours
        CHECK(Planner::next_at(9 * 60, at(mon, 2)) == at(mon, 9) && Planner::next_at(9 * 60, at(mon, 9)) == at(mon + 1, 9));
        {
            SqliteStore d2;
            CHECK(d2.open(":memory:", /*seed_if_empty=*/false));
            SchedulerEngine sch2(d2);
            Planner p2(d2, sch2);
            TaskBlock gym{};
            gym.id = "gym"; gym.title = "gym"; gym.start_date = day_key(mon); gym.start_time = "09:00"; gym.duration_minutes = 60; gym.repeat = RepeatRule::daily();
            CHECK(d2.upsert_task(gym));
            // One time set by hand, the others around it and the blocks of the next day
            CHECK(p2.plan_slots({{25, 0}, {30, at(mon, 11)}, {45, 0}}, at(mon, 2)) == (std::vector<int64_t>{at(mon, 10, 10), at(mon, 11), at(mon, 11, 40)}));

            // Due: the day before, the day itself, and again 3 hours before the task hours end
            ShelfItem i{};
            i.id = "tax"; i.title = "tax"; i.shelf = 0; i.due_day = day_key(mon + 1);
            CHECK(d2.upsert_shelf_item(i));
            const auto due = [&](int64_t t) { const auto v = p2.due_now(t); p2.mark_due(v, t); return v.empty() ? std::string("-") : v[0].note; };
            CHECK(due(at(mon, 8)) == "-" && due(at(mon, 9)) == "Due tomorrow" && due(at(mon, 12)) == "-" && due(at(mon, 20)) == "-");
            CHECK(due(at(mon + 1, 8)) == "-" && due(at(mon + 1, 9)) == "Due today" && due(at(mon + 1, 18)) == "-");
            CHECK(due(at(mon + 1, 19)) == "Due today" && due(at(mon + 1, 21)) == "-" && due(at(mon + 2, 10)) == "Overdue" && due(at(mon - 1, 10)) == "-");
            CHECK(d2.delete_shelf_item("tax") && due(at(mon + 3, 10)) == "-");

            // Missed long ago while Lucent was closed: blocks and clock habits, by time
            HabitTrigger h{};
            h.id = "pills"; h.title = "pills"; h.trigger_type = TriggerType::Clock; h.trigger_spec = "08:00";
            CHECK(d2.upsert_habit(h));
            const auto m = sch2.collect_missed_reminders(at(mon + 4, 15));
            CHECK(m.fire_now.empty() && m.stale.size() == 2 && m.stale[0].title == "pills" && reminder_when(m.stale[1], at(mon + 5, 10)) == "Missed yesterday at 09:00");
            CHECK(sch2.collect_missed_reminders(at(mon + 4, 16)).stale.empty());
        }

        // Pausing with a note: it stays with the running block, never with the task
        CHECK(s.start_task("old", false, at(mon, 9)));
        s.note_next_step("Problem 4");
        CHECK(s.session().tiny_action == "Problem 4" && pdb.get_task("old")->tiny_action == "Open" && ids(at(mon, 9)).find("old") == std::string::npos);
        CHECK(s.start_task("gym", false, at(mon, 9)));
        s.note_next_step("Bench");
        CHECK(s.session().tiny_action == "Bench" && pdb.get_task("gym")->tiny_action == "Open");

        // The checklist belongs to the running block; nothing of it is kept for the next time
        {
            SqliteStore cdb;
            CHECK(cdb.open(":memory:", /*seed_if_empty=*/false));
            TaskBlock t{};
            t.id = "ph"; t.title = "Physics"; t.start_time = "09:00"; t.start_date = day_key(mon); t.strictness = Strictness::L3_Lockdown;
            t.tiny_action = "Open"; t.steps = "Read\nCopy\n\n  Solve ";
            CHECK(cdb.upsert_task(t) && cdb.get_task("ph")->steps == t.steps);
            SchedulerEngine cs(cdb);
            const auto marks = [&]() { std::string m; for (const auto& i : cs.session().checklist) m += i.done ? 'x' : '-'; return m; };
            CHECK(cs.start_task("ph", false, at(mon, 9)) && marks() == "----" && cs.session().checklist[3].text == "Solve" && cs.session().tiny_action == "Open");
            cs.toggle_step(0); cs.toggle_step(1);
            CHECK(marks() == "xx--" && cs.session().tiny_action == "Copy");
            cs.toggle_step(1);
            CHECK(marks() == "x---" && cs.session().tiny_action == "Read");
            cs.toggle_step(1); cs.toggle_step(99); cs.add_step("  Ask Sam "); cs.add_step("  ");
            CHECK(marks() == "xx---" && cs.session().checklist[4].text == "Ask Sam" && cs.session().checklist[4].extra);
            cs.save_session(at(mon, 9, 5), true);                       // a restart keeps the ticks
            SchedulerEngine again(cdb);
            CHECK(again.restore_session(at(mon, 9, 6)) && again.session().checklist == cs.session().checklist && again.session().tiny_action == "Copy");
            TaskBlock e = *cdb.get_task("ph");                          // an edit keeps the ticks of what is still there
            e.steps = "Copy\nRead\nSolve"; cdb.upsert_task(e); cs.refresh_steps(e);
            CHECK(marks() == "x-x--" && cs.session().tiny_action == "Copy");
            cs.note_next_step("Solve");
            CHECK(cs.session().tiny_action == "Solve" && cdb.get_task("ph")->tiny_action == "Open");
            cs.stop_active(at(mon, 9, 20));
            CHECK(cs.start_task("ph", false, at(mon, 10)) && marks() == "----" && cs.session().pickup.empty() && cs.session().tiny_action == "Open"); // from the beginning
            cs.note_next_step("Solve"); cs.toggle_step(3);
            CHECK(cs.session().tiny_action == "Open");                  // from the noted step on, then what came before
            for (size_t i = 0; i < 3; ++i) cs.toggle_step(i);
            CHECK(marks() == "xxxx" && cs.session().active);            // ticking everything ends nothing
            cs.stop_active(at(mon, 10, 5));
            CHECK(cs.start_task("ph", false, at(mon, 11)));
            cs.note_next_step("Call the office");                       // the user's own words
            CHECK(cs.session().tiny_action == "Call the office");
            cs.toggle_step(0);
            CHECK(cs.session().tiny_action == "Copy");
            cs.session().soft_ended = true;
            CHECK(cs.complete_active(at(mon, 12)) && cdb.get_task("ph")->completed); // nothing had to be ticked
            // From a shelf to a block, with all its steps
            Planner cp(cdb, cs);
            ShelfItem si{};
            si.id = "it"; si.shelf = 0; si.title = "Report"; si.tiny_action = "Open"; si.steps = "Write\nSend";
            CHECK(cdb.upsert_shelf_item(si));
            const auto w2 = cp.waiting(at(mon, 13));
            CHECK(w2.size() == 1 && w2[0].more == "Write\nSend");
            const auto made = cdb.get_task(cp.schedule(w2[0], at(mon, 13), 25, PadConfig{}));
            CHECK(made && made->steps == "Write\nSend" && made->tiny_action == "Open");
            // An item keeps a length of its own; another one for the day goes to the block
            si.id = "long"; si.title = "Long"; si.est_minutes = 300;
            CHECK(cdb.upsert_shelf_item(si));
            const auto w3 = cp.waiting(at(mon, 13));
            CHECK(w3.size() == 1 && w3[0].minutes == 300);
            const auto longer = cdb.get_task(cp.schedule(w3[0], at(mon, 13), 95, PadConfig{}));
            CHECK(longer && longer->duration_minutes == 95 && longer->end_time == "14:35");
            CHECK(cdb.delete_task(longer->id));
            CHECK(checklist::split_list("- a\r\n* b\n\n3. c\n12) d\n[ ] e\n- [x] f\n\xE2\x80\xA2 g\n2026 plan") ==
                  (std::vector<std::string>{"a", "b", "c", "d", "e", "f", "g", "2026 plan"}));
            CHECK(checklist::steps_of("Start for 5 minutes", "x") == std::vector<std::string>{"x"} && checklist::more_of({"a", "b", "c"}) == "b\nc");
        }

        AppSettings prefs = pdb.load_settings();
        CHECK(prefs.morning_plan && prefs.time_checks && prefs.plan_day.empty());
        prefs.morning_plan = prefs.time_checks = false; prefs.plan_day = "2026-12-28";
        CHECK(pdb.save_settings(prefs) && !pdb.load_settings().morning_plan && !pdb.load_settings().time_checks && pdb.load_settings().plan_day == "2026-12-28");
        CHECK(prefs.task_from_min == 540 && prefs.task_to_min == 1320);
        prefs.task_from_min = 840; prefs.task_to_min = 120;
        CHECK(pdb.save_settings(prefs) && pdb.load_settings().task_from_min == 840 && pdb.load_settings().task_to_min == 120);

        // Days off: 3, and one more for every 2 days worked
        CHECK(pdb.save_app_state("work_done_since", std::to_string(at(mon - 1, 0))));
        const auto worked = [&](int64_t day, const char* kind = "block", LifeBucket b = LifeBucket::Work, bool done = true) {
            SessionLog l{};
            l.completed = done;
            l.day_bucket = day_key(day); l.started_epoch_s = at(day, 10); l.ended_epoch_s = at(day, 11); l.duration_sec = 3600;
            l.title = "w"; l.bucket = b; l.source_kind = kind;
            return pdb.add_session_log(l);
        };
        const auto off = [&](int64_t day) { return pdb.days_off(day_key(day)); };
        CHECK(worked(mon - 1) && worked(mon - 2)); // before days off were counted

        CHECK(off(mon).left == 3 && off(mon).work_days_to_next == 2 && !off(mon).today && !off(mon).worked_today);
        CHECK(worked(mon + 3, "block", LifeBucket::Work, false) && !off(mon + 3).worked_today && off(mon + 3).work_sec_today == 3600); // stopped early
        CHECK(pdb.save_app_state("work_done_since", std::to_string(at(mon + 4, 0))) && off(mon + 3).worked_today); // it counted until the rule changed
        CHECK(pdb.save_app_state("work_done_since", std::to_string(at(mon - 1, 0))) && !off(mon + 3).worked_today);

        CHECK(pdb.set_day_off(day_key(mon), true) && pdb.set_day_off(day_key(mon), true) && off(mon).left == 2 && off(mon).today);
        CHECK(worked(mon) && off(mon).left == 2 && off(mon).work_days_to_next == 2); // Anki on a day off is no working day
        CHECK(pdb.set_day_off(day_key(mon + 1), true) && pdb.set_day_off(day_key(mon + 2), true) && off(mon + 3).left == 0);
        CHECK(worked(mon + 3) && worked(mon + 3) && off(mon + 3).left == 0 && off(mon + 3).work_days_to_next == 1 && off(mon + 3).worked_today);
        CHECK(worked(mon + 4, "habit") && worked(mon + 4, "block", LifeBucket::Fun) && off(mon + 4).left == 0 && !off(mon + 4).worked_today);
        CHECK(worked(mon + 5) && off(mon + 5).left == 1 && off(mon + 5).work_days_to_next == 2);
        CHECK(pdb.set_day_off(day_key(mon + 2), false) && off(mon + 5).left == 2);
        // Taken after work (Quit Until Tomorrow): it costs a day, and the work still counts
        CHECK(worked(mon + 6) && off(mon + 6).left == 2 && off(mon + 6).work_days_to_next == 1);
        CHECK(pdb.set_day_off(day_key(mon + 6), true) && pdb.set_day_off(day_key(mon + 6), true));
        CHECK(off(mon + 6).left == 1 && off(mon + 6).today && off(mon + 6).work_days_to_next == 1);
        CHECK(pdb.set_day_off(day_key(mon + 6), false) && off(mon + 6).left == 2 && !off(mon + 6).today);

        // Quitting for an hour: twice a day
        CHECK(prefs.reopen_when_closed && hour_quits_left(prefs, "2026-12-28") == 2);
        count_hour_quit(prefs, "2026-12-28");
        CHECK(hour_quits_left(prefs, "2026-12-28") == 1);
        count_hour_quit(prefs, "2026-12-28");
        prefs.reopen_when_closed = false;
        CHECK(pdb.save_settings(prefs));
        prefs = pdb.load_settings();
        CHECK(!prefs.reopen_when_closed && prefs.task_to_min == 120 && hour_quits_left(prefs, "2026-12-28") == 0 && hour_quits_left(prefs, "2026-12-29") == 2);
        count_hour_quit(prefs, "2026-12-29");
        CHECK(hour_quits_left(prefs, "2026-12-29") == 1);

        TimeCheck c;
        int64_t now = at(mon, 9);
        using Doing = TimeCheck::Doing;
        const auto run = [&](int secs, const char* place, Doing d = Doing::Using) { for (int i = 0; i < secs; ++i) if (c.on_time(++now, 1, d, place)) return i + 1; return 0; };
        CHECK(run(TimeCheck::kDueSec + 60, "youtube.com") == 0 && c.mostly() == "youtube.com");
        CHECK(run(5, "Code") == 1);                         // the next switch of apps
        for (int i = 0; i < 3; ++i) { // an hour of quiet, every time
            c.wait_until(now + TimeCheck::kFreeSec);
            CHECK(run(3590, "Code") == 0 && run(30, "Code") > 0);
        }
        // A block that has only just begun holds the count, one of 3 minutes starts it over
        ActiveSession b{};
        CHECK(TimeCheck::doing(false, b, false, false) == Doing::Using && TimeCheck::doing(false, b, true, true) == Doing::Away && TimeCheck::doing(false, b, false, true) == Doing::Held);
        b.active = true; b.elapsed_seconds = 179;
        const int before = c.used_sec();
        CHECK(TimeCheck::doing(false, b, false, false) == Doing::Held && !c.on_time(++now, 1, Doing::Held, "Code") && c.used_sec() == before && before > 0);
        b.elapsed_seconds = 180;
        CHECK(TimeCheck::doing(false, b, false, false) == Doing::Rest && TimeCheck::doing(true, ActiveSession{}, false, false) == Doing::Rest);
        CHECK(!c.on_time(++now, 1, Doing::Rest, "Code") && c.used_sec() == 0);
        CHECK(run(TimeCheck::kDueSec + TimeCheck::kPatienceSec, "Code") == TimeCheck::kDueSec + TimeCheck::kPatienceSec);
        CHECK(run(TimeCheck::kLongAwaySec - 1, "", Doing::Away) == 0 && c.used_sec() > 0 && !c.long_away());
        CHECK(run(1, "", Doing::Away) == 0 && c.used_sec() == 0 && c.long_away()); // away half an hour is a break
        CHECK(run(600, "Code") == 0 && !c.long_away() && c.used_sec() == 600);
        CHECK(!c.on_time(now += 7200, 7200, Doing::Away, "") && c.used_sec() == 0); // so is sleep
    }

    // Park & Close, Off-Duty, After Block habits, delays and what a session logs
    {
        SqliteStore sdb;
        CHECK(sdb.open(":memory:", /*seed_if_empty=*/false));
        const int64_t today = local_day_of(static_cast<int64_t>(std::time(nullptr)));
        const auto at = [&](int64_t day, int h, int m = 0) { return local_epoch_at(day, h * 60 + m); };
        const auto add = [&](const char* id, const char* start, int64_t day, bool daily, LifeBucket b = LifeBucket::Work) {
            TaskBlock t{};
            t.id = id; t.title = id; t.start_time = start; t.start_date = day_key(day); t.bucket = b;
            t.strictness = Strictness::L1_Gentle;
            if (daily) t.repeat = RepeatRule::daily();
            return sdb.upsert_task(t);
        };
        const auto fired = [&](SchedulerEngine& s, int64_t when) {
            std::string ids;
            for (const auto& e : s.tick(1, when).fired_reminders) ids += e.source_id + " ";
            return ids;
        };
        CHECK(add("once", "19:00", today, false));
        CHECK(add("night", "02:00", today + 1, false));            // still this logical day
        CHECK(add("daily", "20:00", today - 3, true));
        CHECK(add("later", "09:00", today + 4, false));
        CHECK(add("fun", "21:00", today, false, LifeBucket::Fun));
        CHECK(add("done", "17:00", today - 3, true));
        CHECK(sdb.mark_task_completed_for_day("done", day_key(today)));
        SchedulerEngine s(sdb);
        CHECK(s.count_unfinished_work(at(today, 18)) == 2 && s.park_work(at(today, 18)) == 2);
        CHECK(s.count_unfinished_work(at(today, 18)) == 0);
        CHECK(fired(s, at(today, 19)).empty() && fired(s, at(today, 20)) == "daily "); // a repeating block still reminds
        CHECK(fired(s, at(today, 21)) == "fun ");
        CHECK(sdb.get_task("once")->start_date == day_key(today + 1) && sdb.get_task("night")->start_date == day_key(today + 2));
        CHECK(sdb.get_task("later")->start_date == day_key(today + 4));
        CHECK(fired(s, at(today + 1, 2)).empty());
        CHECK(s.next_scheduled_reminder(at(today + 1, 18))->source_id == "once"); // what Android sets its alarm for
        CHECK(fired(s, at(today + 1, 19)) == "once ");
        CHECK(fired(s, at(today + 1, 20)) == "daily ");
        CHECK(fired(s, at(today + 4, 9)) == "later ");

        AppSettings prefs = sdb.load_settings();
        CHECK(prefs.input_stats_enabled);
        prefs.off_duty = true; prefs.off_duty_day = day_key(today); prefs.input_stats_enabled = false;
        CHECK(sdb.save_settings(prefs));
        prefs = sdb.load_settings();
        CHECK(prefs.off_duty && prefs.off_duty_day == day_key(today) && !prefs.input_stats_enabled);
        CHECK(!end_off_duty_if_over(prefs, s.day_bucket(at(today + 1, 3, 59))) && prefs.off_duty);
        CHECK(end_off_duty_if_over(prefs, s.day_bucket(at(today + 1, 4))) && !prefs.off_duty);
        CHECK(!end_off_duty_if_over(prefs, "2030-01-01"));

        // A clock habit typed as 9:00
        HabitTrigger h{};
        h.id = "clock"; h.title = "Water"; h.trigger_type = TriggerType::Clock; h.trigger_spec = "9:00";
        CHECK(sdb.upsert_habit(h) && sdb.list_habits()[0].trigger_spec == "09:00");
        CHECK(fired(s, at(today + 6, 9)) == "clock ");
        // Delayed: back once, 15 minutes later, and also after a restart; more than an hour late it joins what was missed
        CHECK(sdb.delay_habit("clock", at(today + 6, 9, 20)) && fired(s, at(today + 6, 9, 19)).empty());
        {
            SchedulerEngine later(sdb);
            CHECK(fired(later, at(today + 6, 9, 20)) == "clock " && fired(later, at(today + 6, 9, 21)).empty());
            CHECK(sdb.delay_habit("clock", at(today + 6, 10)));
            const auto r = later.tick(1, at(today + 6, 11, 1));
            CHECK(r.fired_reminders.empty() && r.missed.size() == 1 && r.missed[0].fire_epoch_s == at(today + 6, 10) && later.tick(1, at(today + 6, 11, 2)).missed.empty());
        }
        CHECK(sdb.delete_habit("clock"));

        // An After Block habit follows every completed block, but not itself
        h.id = "after"; h.trigger_type = TriggerType::AfterBlock; h.trigger_spec = "After Block";
        CHECK(sdb.upsert_habit(h));
        const int64_t t0 = at(today, 12);
        const auto run = [&](const char* kind, int secs, int64_t start) -> int {
            if (!s.start_ad_hoc("X", "", "", LifeBucket::Work, Strictness::L1_Gentle, 25, PadConfig{}, false, start, kind)) return -1;
            if (secs > 0) s.tick(secs, start + secs);
            return static_cast<int>(s.complete_block(start + secs).size());
        };
        CHECK(run("ad_hoc", 600, t0) == 1 && run("block", 600, t0 + 700) == 1);
        CHECK(run("habit", 60, t0 + 1400) == 0);
        CHECK(s.complete_block(t0 + 1500).empty());          // nothing was running
        CHECK(run("ad_hoc", 0, t0 + 1600) == 1);
        const auto logs = sdb.list_session_logs({});
        CHECK(logs.size() == 4 && logs[0].duration_sec == 0 && logs[0].completed); // finished at once: 0 s, not 60
        // Shrunk after 10 minutes and left to run out: all of it counts. One long step adds no more than was left
        CHECK(s.start_ad_hoc("X", "", "", LifeBucket::Work, Strictness::L1_Gentle, 50, PadConfig{}, false, t0 + 2000));
        s.tick(600, t0 + 2600);
        s.session().remaining_seconds = s.session().total_seconds = 600;
        CHECK(s.tick(5000, t0 + 7600).soft_block_ended);
        s.complete_block(t0 + 7600);
        CHECK(sdb.list_recent_session_logs(1)[0].duration_sec == 1200);

        // Delays count per day, and starting the block clears them
        const auto delays = [&]() { return sdb.get_task("daily")->snooze_count; };
        CHECK(sdb.increment_task_snooze("daily", "2026-01-05") && sdb.increment_task_snooze("daily", "2026-01-05") && delays() == 2);
        CHECK(sdb.increment_task_snooze("daily", "2026-01-06") && delays() == 1);
        CHECK(s.start_task("daily", false, t0 + 8000) && delays() == 0);
        s.stop_active(t0 + 8000, false);

        CHECK(sdb.save_muted_apps({"b.exe", "a.exe"}) && sdb.list_muted_apps() == std::vector<std::string>({"a.exe", "b.exe"}));
        CHECK(sdb.save_muted_apps({}) && sdb.list_muted_apps().empty());

        // Episode numbers of any length
        ShelfItem item{};
        item.id = "ep"; item.title = "Show";
        for (const auto& [from, to] : std::vector<std::pair<std::string, std::string>>{
                 {"Ep 12", "Ep 13"}, {"Ep 09", "Ep 10"}, {"Ep 99", "Ep 100"}, {"S2 E9 (dub)", "S2 E10 (dub)"}, {"", "Ep 2"}, {"Part", "Part +1"},
                 {"Ep 99999999999999999999", "Ep 100000000000000000000"}}) {
            item.progress_cursor = from;
            CHECK(sdb.upsert_shelf_item(item) && sdb.advance_shelf_progress("ep") == to);
        }
        std::unordered_set<std::string> ids;
        for (int i = 0; i < 20000; ++i) ids.insert(SqliteStore::generate_id("t")); // 24 bits collided about 12 times here
        CHECK(ids.size() == 20000 && ids.begin()->size() == 18);
    }

    // A database that cannot be used is an error, not an app that saves nothing; blocks silenced by an
    // older Park & Close ring again
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / ("lucent_open_" + SqliteStore::generate_id("t"));
        fs::create_directories(dir);
        const auto at = [&](const char* name) { const auto u = (dir / name).u8string(); return std::string(u.begin(), u.end()); };
        std::ofstream(dir / "bad.db", std::ios::binary) << std::string(4096, 'x');
        {
            SqliteStore bad;
            CHECK(!bad.open(at("bad.db"), false) && !bad.is_open() && !bad.last_error().empty());
            CHECK(!bad.open(at("no_such_folder/x.db"), false) && !bad.is_open() && !bad.last_error().empty());
        }
        CHECK(fs::file_size(dir / "bad.db") == 4096); // left as it was
        TaskBlock t{};
        t.id = "p"; t.title = "Parked"; t.status = "parked_tomorrow";
        {
            SqliteStore a;
            CHECK(a.open(at("ok.db"), false) && a.upsert_task(t));
        }
        SqliteStore b;
        CHECK(b.open(at("ok.db"), false) && b.get_task("p")->status == "scheduled");
        b.close();
        fs::remove_all(dir);
    }

    // A long title pairs with the extension's even when one of them was cut
    {
        const std::string a(300, 'a');
        CHECK(ActivityTracker::same_page_title("Docs - Google Chrome", "Docs"));
        CHECK(!ActivityTracker::same_page_title("Docs - Google Chrome", "Mail"));
        CHECK(!ActivityTracker::same_page_title("New Tab - Google Chrome", ""));
        CHECK(ActivityTracker::same_page_title(a + "b", a + "b and the rest"));
        CHECK(ActivityTracker::same_page_title(a + "\xE2\x80\xA6 - Google Chrome", a + "b"));
        CHECK(!ActivityTracker::same_page_title(a + "b", a + "c"));
        CHECK(!ActivityTracker::same_page_title("Do - Google Chrome", "Docs"));
    }

    // The localhost API answers the browser extension only
    {
        namespace lb = loopback;
        const auto ok = [](const std::string& headers) {
            lb::Request r;
            return lb::parse_request("POST /api/v1/browser-heartbeat HTTP/1.1\r\n" + headers + "\r\n{}", r) &&
                   lb::from_extension(r, 56100);
        };
        const std::string host = "Host: 127.0.0.1:56100\r\n";
        CHECK(ok(host + "Origin: chrome-extension://abcdef\r\n"));
        CHECK(ok(host + "Origin: moz-extension://1b2c\r\n"));
        CHECK(ok(host + "X-Lucent-Extension: 1\r\n"));
        CHECK(ok(host + "origin: null\r\nx-lucent-extension: 1\r\n"));
        CHECK(!ok(host));                                                  // a script without an origin
        CHECK(!ok(host + "Origin: https://evil.example\r\n"));
        CHECK(!ok(host + "Origin: null\r\n"));                             // a sandboxed frame
        CHECK(!ok(host + "Origin: https://evil.example\r\nX-Lucent-Extension: 1\r\n"));
        CHECK(!ok(host + "Origin: https://a-extension.com\r\n"));
        CHECK(!ok("Host: evil.example:56100\r\nX-Lucent-Extension: 1\r\n")); // a name pointed at 127.0.0.1
        CHECK(!ok("Origin: chrome-extension://abcdef\r\n"));

        lb::Request r;
        CHECK(!lb::parse_request("POST /x HTTP/1.1\r\nHost: a\r\n", r)); // headers still arriving
        CHECK(!lb::parse_request("nonsense\r\n\r\n", r));
        CHECK(lb::parse_request("POST /x HTTP/1.1\r\nContent-Length: 12\r\n\r\n{\"a\"", r));
        CHECK(r.method == "POST" && r.path == "/x" && r.content_length == 12 && r.body == "{\"a\"");
    }

    // Private windows are told by what the browser adds to the title, not by the page's own words
    for (const char* t : {"News - Google Chrome (Incognito)", "News \xE2\x80\x94 Mozilla Firefox Private Browsing",
                          "New tab - [InPrivate] - Microsoft Edge", "Zen Browser Private Browsing"}) {
        CHECK(ActivityTracker::is_private_browser_title(t));
    }
    CHECK(!ActivityTracker::is_private_browser_title("How incognito mode works - Google Chrome"));
    CHECK(!ActivityTracker::is_private_browser_title("Private browsing \xE2\x80\x94 Zen Browser"));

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

    }

    // Text fields: cursor, selection and editing anywhere in the text
    {
        namespace te = text_edit;
        std::wstring s = L"docs\\.google\\.com";
        te::State st;                                   // a field starts with the cursor at its end
        te::insert(st, s, L"!", 100);
        CHECK(s == L"docs\\.google\\.com!" && st.caret == s.size());
        CHECK(te::erase(st, s, /*forward=*/false, /*word=*/false) && s == L"docs\\.google\\.com");
        te::step(st, s, /*forward=*/false, /*word=*/true, /*extend=*/false);
        CHECK(st.caret == s.size() - 3);                // before "com"
        te::step(st, s, false, true, false);
        te::step(st, s, false, true, false);
        CHECK(st.caret == 6);                           // before "google"
        te::step(st, s, true, true, /*extend=*/true);
        CHECK(te::selected(st, s) == L"google");
        te::insert(st, s, L"mozilla", 100);
        CHECK(s == L"docs\\.mozilla\\.com" && st.caret == 13 && !te::has_selection(st));
        te::move_to(st, s, 0, false);
        CHECK(!te::erase(st, s, false, false));         // nothing before the start
        CHECK(te::erase(st, s, /*forward=*/true, true) && s == L"\\.mozilla\\.com");
        // Left and Right close a selection on the side moved toward
        st = {5, 2};
        te::step(st, s, false, false, false);
        CHECK(st.caret == 2 && st.anchor == 2);
        st = {2, 5};
        te::step(st, s, true, false, false);
        CHECK(st.caret == 5 && st.anchor == 5);
        const auto w = te::word_at(s, 4);
        CHECK(s.substr(w.first, w.second - w.first) == L"mozilla");
        // The limit counts what stays; pasted line breaks are dropped
        std::wstring n = L"12";
        te::State ns{0, n.size()};
        te::insert(ns, n, L"3\n45", 3);
        CHECK(n == L"345");
        // Text replaced underneath: positions past the end mean the end
        te::State far_{40, 40};
        std::wstring shorter = L"ab";
        CHECK(te::erase(far_, shorter, false, false) && shorter == L"a");
        // Never inside a surrogate pair
        std::wstring emoji = std::wstring{L'a', static_cast<wchar_t>(0xD83D), static_cast<wchar_t>(0xDE00), L'z'};
        te::State es{4, 4};
        te::step(es, emoji, false, false, false);
        te::step(es, emoji, false, false, false);
        CHECK(es.caret == 1);
        CHECK(te::erase(es, emoji, true, false) && emoji == L"az");
    }
    // A private window's title says the same as the page's own
    CHECK(ActivityTracker::clean_browser_title("News - YouTube - Google Chrome (Incognito)") == "News - YouTube");
    CHECK(ActivityTracker::clean_browser_title("News \xE2\x80\x94 Mozilla Firefox Private Browsing") == "News");
    CHECK(ActivityTracker::clean_browser_title("News - [InPrivate] - Microsoft Edge") == "News");
    CHECK(ActivityTracker::clean_browser_title("Zen Browser Private Browsing").empty());
    CHECK(ActivityTracker::infer_domain_from_title("chrome.exe", "Cats - YouTube - Google Chrome (Incognito)") == "youtube.com");
    CHECK(ActivityTracker::is_browser_internal_title("New Incognito tab"));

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

    // A day changed on its own shows as changed everywhere: dialogs, digest, delays, and around midnight
    {
        const int64_t mon = days_from_civil(2026, 12, 28);
        const auto at = [&](int64_t day, int h, int m = 0) { return local_epoch_at(day, h * 60 + m); };
        const auto daily = [&](const char* id, const char* start) {
            TaskBlock t{};
            t.id = id; t.title = id; t.start_time = start; t.duration_minutes = 30;
            t.start_date = day_key(mon - 7); t.repeat = RepeatRule::daily();
            return t;
        };
        TaskBlock t = daily("grammar", "18:30");
        t.exceptions.push_back({day_key(mon), false, day_key(mon), "19:30", 30});
        CHECK(moved_today_text(t, mon) == "19:30" && moved_today_text(t, mon + 1).empty());
        // The next days leave out a skipped one, a start that has passed, and a day counted twice
        CHECK(next_days_text(t, at(mon, 19)) == "Mon 28 Dec, Tue 29 Dec, Wed 30 Dec" && next_days_text(t, at(mon, 20)) == "Tue 29 Dec, Wed 30 Dec, Thu 31 Dec");
        TaskBlock gaps = daily("gaps", "18:30");
        gaps.exceptions = {{day_key(mon + 1), true, "", "", 0}, {day_key(mon + 2), false, day_key(mon + 3), "10:00", 30}};
        CHECK(next_days_text(gaps, at(mon, 9), 2) == "Mon 28 Dec, Thu 31 Dec");
        gaps.start_date = day_key(mon + 30);
        CHECK(next_days_text(gaps, at(mon, 9), 1) == short_date(mon + 30, mon));

        SqliteStore d;
        CHECK(d.open(":memory:", /*seed_if_empty=*/false));
        SchedulerEngine s(d);
        TaskBlock once{};
        once.id = "once"; once.title = "once"; once.start_date = day_key(mon + 3); once.start_time = "08:00";
        CHECK(d.upsert_task(t) && d.upsert_task(daily("anki", "19:00")) && d.upsert_task(once));
        CHECK(d.mark_task_completed_for_day("anki", day_key(mon)));
        CHECK(s.blocks_digest(at(mon, 18)) == "- Today 19:00 [x] anki (Work, Focused)\n- Today 19:30 [ ] grammar (Work, Focused)\n- 08:00 [ ] once (Work, Focused, Thu 31 Dec)\n");
        CHECK(s.blocks_digest(at(mon + 1, 18)).find("- Today 18:30 [ ] grammar") == 0); // the next day as usual

        // Delayed: the start that reminded moves, not one later that day, nor today's when yesterday's card was still open
        const auto starts = [&](const char* id, int64_t day) {
            std::string out;
            const auto x = d.get_task(id);
            if (x) for (const auto& o : occurrences_on(*x, day, at(day, 0))) out += hhmm_of(o.start_min) + " ";
            return out;
        };
        TaskBlock two = daily("two", "18:30");
        two.exceptions.push_back({day_key(mon - 1), false, day_key(mon), "10:00", 45});
        CHECK(d.upsert_task(two) && starts("two", mon) == "10:00 18:30 ");
        const auto delayed = s.delay_task("two", 15, at(mon, 10, 1));
        CHECK(delayed && delayed->snooze_count == 1 && starts("two", mon) == "10:16 18:30 " && starts("two", mon + 1) == "18:30 ");
        CHECK(occurrences_on(*d.get_task("two"), mon, 0).front().duration_min == 45);
        CHECK(s.delay_task("two", 15, at(mon, 10, 17)) && starts("two", mon) == "10:32 18:30 ");
        CHECK(d.upsert_task(daily("open", "18:30")) && s.delay_task("open", 15, at(mon + 1, 9)));
        CHECK(starts("open", mon).empty() && starts("open", mon + 1) == "09:15 18:30 ");
        CHECK(d.upsert_task(daily("late", "23:50")) && s.delay_task("late", 15, at(mon, 23, 50)));
        CHECK(starts("late", mon).empty() && starts("late", mon + 1) == "00:05 23:50 ");
        const auto o1 = s.delay_task("once", 15, at(mon + 3, 8));
        CHECK(o1 && o1->start_time == "08:15" && o1->end_time == "09:15" && !s.delay_task("gone", 15, at(mon, 8)));

        // Lucent closed at 23:50 and opened at 00:10: still today, so the block and the habit are not lost
        {
            SqliteStore n;
            CHECK(n.open(":memory:", /*seed_if_empty=*/false));
            SchedulerEngine ns(n);
            HabitTrigger h{};
            h.id = "pills"; h.title = "pills"; h.trigger_type = TriggerType::Clock; h.trigger_spec = "23:55";
            CHECK(n.upsert_task(daily("read", "23:50")) && n.upsert_task(daily("noon", "12:00")) && n.upsert_habit(h));
            const auto m = ns.collect_missed_reminders(at(mon + 1, 0, 10));
            CHECK(m.fire_now.size() == 2 && m.fire_now[0].title == "read" && m.fire_now[1].title == "pills");
            CHECK(m.stale.size() == 1 && m.stale[0].title == "noon");
            const auto again = ns.collect_missed_reminders(at(mon + 1, 0, 20));
            CHECK(again.fire_now.empty() && again.stale.empty());
            // After the reset, the evening before is another day; the next evening reminds as usual
            CHECK(ns.collect_missed_reminders(at(mon + 1, 9)).fire_now.empty());
            CHECK(ns.tick(1, at(mon + 1, 23, 50)).fired_reminders.size() == 1);
            CHECK(ns.tick(1, at(mon + 1, 23, 55)).fired_reminders.size() == 1);
        }

        // Started before the daily reset and finished after it: the new day's block is still to do
        CHECK(d.upsert_task(daily("night", "03:30")) && s.start_task("night", false, at(mon + 1, 3, 40)));
        CHECK(s.complete_active(at(mon + 1, 4, 10)));
        CHECK(task_completed_for_day(*d.get_task("night"), day_key(mon)) && !task_completed_for_day(*d.get_task("night"), day_key(mon + 1)));
    }

    // A block completed by accident goes on as if nothing had happened; one that is done can be marked as not done later
    {
        SqliteStore d;
        CHECK(d.open(":memory:", /*seed_if_empty=*/false));
        const int64_t mon = days_from_civil(2026, 12, 28);
        const std::string today = day_key(mon);
        const auto at = [&](int64_t day, int h, int m = 0) { return local_epoch_at(day, h * 60 + m); };
        const auto add = [&](const char* id, const char* start, bool daily) {
            TaskBlock t{};
            t.id = id; t.title = id; t.start_time = start; t.start_date = day_key(mon); t.duration_minutes = 60;
            t.tiny_action = "one"; t.steps = "two"; t.strictness = Strictness::L2_Focused;
            if (daily) t.repeat = RepeatRule::daily();
            return d.upsert_task(t);
        };
        const auto done = [&](const char* id, const std::string& day) { return task_completed_for_day(*d.get_task(id), day); };
        CHECK(add("daily", "12:00", true) && add("once", "15:00", false));
        SchedulerEngine s(d);
        CHECK(!s.can_undo_complete() && !s.undo_complete(at(mon, 9)));

        // Undone at once: the same clock, steps, pauses and start, and nothing of it in the statistics
        CHECK(s.start_task("daily", false, at(mon, 10)));
        s.tick(600, at(mon, 10, 10));
        s.toggle_step(0);
        CHECK(s.pause_for(5) && s.complete_active(at(mon, 10, 10)) && done("daily", today) && d.list_session_logs({}).size() == 1);
        CHECK(d.list_session_logs({})[0].task_id == "daily");
        CHECK(s.undo_complete(at(mon, 10, 11)) && !s.can_undo_complete() && !done("daily", today) && d.list_session_logs({}).empty());
        CHECK(d.get_task("daily")->active && d.list_task_completions(today, today).empty());
        CHECK(s.session().active && !s.session().running && s.session().remaining_seconds == 3000 && s.session().elapsed_seconds == 600 && s.session().pauses_used == 1);
        CHECK(s.session().checklist[0].done && s.session().started_epoch_s == at(mon, 10));
        {   // and a restart goes on with it
            s.save_session(at(mon, 10, 11), true);
            SchedulerEngine later(d);
            CHECK(later.restore_session(at(mon, 10, 11)) && later.session().task_id == "daily");
        }
        // Completed instead of cancelled: after Undo it can be cancelled, and its start reminds as if it had never run
        s.stop_active(at(mon, 10, 12), false);
        CHECK(s.start_task("once", false, at(mon, 10, 20)));
        s.tick(5, at(mon, 10, 20));
        CHECK(s.complete_active(at(mon, 10, 20)) && d.get_task("once")->completed && s.upcoming_clock_reminders(at(mon, 10, 21)).size() == 1);
        CHECK(s.undo_complete(at(mon, 10, 21)) && s.cancel_active(at(mon, 10, 21)) && !s.session().active && !d.get_task("once")->completed);
        CHECK(s.tick(1, at(mon, 15)).fired_reminders.size() == 1 && d.list_session_logs({}).empty());

        // A block whose time was up asks again; one without a schedule comes back too; a habit does not
        CHECK(s.start_ad_hoc("Tidy", "", "", LifeBucket::Hobby, Strictness::L1_Gentle, 5, PadConfig{}, false, at(mon, 16)));
        CHECK(s.tick(300, at(mon, 16, 5)).soft_block_ended && s.complete_active(at(mon, 16, 6)) && s.undo_complete(at(mon, 16, 6)));
        CHECK(s.session().soft_ended && s.session().title == "Tidy" && d.list_session_logs({}).empty());
        CHECK(s.complete_active(at(mon, 16, 7)));
        CHECK(s.start_ad_hoc("Water", "", "", LifeBucket::Rest, Strictness::L1_Gentle, 5, PadConfig{}, false, at(mon, 16, 8), "habit"));
        CHECK(s.complete_active(at(mon, 16, 9)) && !s.can_undo_complete());

        // Something else runs by now: it keeps running, and the time spent counts as for a stopped block
        CHECK(s.start_task("once", false, at(mon, 17)));
        s.tick(400, at(mon, 17, 7));
        CHECK(s.complete_active(at(mon, 17, 7)) && s.start_task("daily", false, at(mon, 17, 8)));
        CHECK(s.undo_complete(at(mon, 17, 8)) && s.session().task_id == "daily" && s.session().active && !d.get_task("once")->completed);
        const auto kept = d.list_recent_session_logs(1)[0];
        CHECK(kept.title == "once" && !kept.completed && kept.duration_sec == 400);
        s.stop_active(at(mon, 17, 9), false);

        // Later, by its day. A short session is gone, as one stopped that early is; both come back as they were
        for (const int day : {0, 1}) {
            CHECK(s.start_task("daily", false, at(mon + day, 18)));
            s.tick(day == 0 ? 60 : 900, at(mon + day, 18, 15));
            CHECK(s.complete_active(at(mon + day, 18, 15)));
        }
        const std::string tue = day_key(mon + 1);
        const auto logs_of = [&](const std::string& day) { return d.list_session_logs({day}); };
        const size_t monday = logs_of(today).size();
        const auto first = s.mark_not_done("daily", today, at(mon + 1, 19));
        CHECK(first && first->logs.size() == 1 && logs_of(today).size() == monday - 1 && done("daily", tue)); // Tuesday stays done
        CHECK(d.list_task_completions(today, tue).count("daily|" + tue) == 1 && d.list_task_completions(today, tue).count("daily|" + today) == 0);
        s.mark_done_again(*first, at(mon + 1, 19));
        CHECK(logs_of(today).size() == monday && done("daily", tue) && d.list_task_completions(today, tue).count("daily|" + today) == 1);
        const auto second = s.mark_not_done("daily", tue, at(mon + 1, 19));
        CHECK(second && !done("daily", tue) && d.get_task("daily")->last_completed_day == today && logs_of(tue).size() == 1 && !logs_of(tue)[0].completed);
        s.mark_done_again(*second, at(mon + 1, 19));
        CHECK(done("daily", tue) && logs_of(tue).size() == 1 && logs_of(tue)[0].completed && logs_of(tue)[0].duration_sec == 900);

        // Completed before its start: marked as not done, that start reminds again
        CHECK(add("early", "20:00", true) && s.start_task("early", false, at(mon + 1, 19)) && s.complete_active(at(mon + 1, 19, 1)));
        const auto fires = [&]() { return s.upcoming_clock_reminders(at(mon + 1, 19, 2)); };
        const auto early_at = [&]() { for (const auto& r : fires()) if (r.source_id == "early") return r.fire_epoch_s; return int64_t{0}; };
        CHECK(early_at() == at(mon + 2, 20));
        const auto third = s.mark_not_done("early", tue, at(mon + 1, 19, 2));
        CHECK(third && early_at() == at(mon + 1, 20));
        s.mark_done_again(*third, at(mon + 1, 19, 2));
        CHECK(early_at() == at(mon + 2, 20));

        // Done on another day than its own, and a session from before they named their block
        CHECK(add("other", "08:00", false) && d.mark_task_completed_for_day("other", tue));
        SessionLog old{};
        old.day_bucket = tue; old.duration_sec = 500; old.ended_epoch_s = at(mon + 1, 20); old.title = "other (5 min)";
        CHECK(d.add_session_log(old));
        const auto fourth = s.mark_not_done("other", today, at(mon + 1, 21));
        CHECK(fourth && fourth->day == tue && fourth->logs.size() == 1 && !d.get_task("other")->completed && d.get_task("other")->last_completed_day.empty());
        CHECK(!s.mark_not_done("gone", tue, at(mon + 1, 21)));
    }

    // The map behind the app: every line closes, none runs behind the title, and a larger window shows the same map
    {
        const terrain::Calm calm{290.0f, 40.0f, 170.0f, 75.0f};
        const auto lines = terrain::contours(1536.0f, 793.0f, calm);
        CHECK(lines.size() > 40);
        std::set<int> levels;
        for (const auto& line : lines) {
            levels.insert(line.level);
            const auto far = [](terrain::Point a, terrain::Point b) { return std::hypot(a.x - b.x, a.y - b.y) > terrain::kStep * 1.5f; };
            CHECK(!far(line.points.front(), line.points.back()));
            for (size_t i = 1; i < line.points.size(); ++i) CHECK(!far(line.points[i - 1], line.points[i]));
            for (const auto& p : line.points) CHECK(p.x < 215.0f || p.x > 365.0f || p.y < 15.0f || p.y > 62.0f);
        }
        CHECK(levels.size() > 20 && levels.count(5) && levels.count(6));
        const terrain::Grid a = terrain::heights(1536.0f, 793.0f, calm), b = terrain::heights(2560.0f, 1400.0f, calm);
        for (int j = 1; j < 100; ++j) for (int i = 1; i < 190; ++i) CHECK(std::abs(a.at(i, j) - b.at(i, j)) < 0.12f);
        for (const auto& line : terrain::contours(0.0f, 0.0f, calm)) CHECK(line.points.size() > 2); // nor is a window without a size a problem
    }

    std::cout << "All lucent_core + SQLite3 + Scheduler + Activity + Guard tests passed! (PCM peak=" << peak << ")\n";
    return 0;
}
