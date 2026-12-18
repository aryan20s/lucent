#include <jni.h>

#include "lucent/activity.hpp"
#include "lucent/decision_cache.hpp"
#include "lucent/gemini_client.hpp"
#include "lucent/guard_engine.hpp"
#include "lucent/pad_synth.hpp"
#include "lucent/scheduler.hpp"
#include "lucent/sqlite_store.hpp"

#include <cstdio>
#include <ctime>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

std::mutex g_mu;
lucent::DecisionCache g_cache;
lucent::SqliteStore g_db;
std::unique_ptr<lucent::SchedulerEngine> g_sched;

int64_t now_epoch() noexcept {
    return static_cast<int64_t>(std::time(nullptr));
}

std::string from_jstring(JNIEnv* env, jstring s) {
    if (!s) return {};
    const char* chars = env->GetStringUTFChars(s, nullptr);
    if (!chars) return {};
    std::string out(chars);
    env->ReleaseStringUTFChars(s, chars);
    return out;
}

// Replace delimiter chars so simple pipe/newline serialization is always safe
std::string clean_field(std::string s) {
    for (char& c : s) {
        if (c == '|' || c == '\n' || c == '\r') c = ' ';
    }
    return s;
}

lucent::PadConfig make_pad_cfg(
    const std::string& seed, jint timbre,
    jfloat min_hz, jfloat max_hz, jfloat step_sec,
    jint notes, jfloat attack, jfloat release, jfloat warmth_hz) {
    lucent::PadConfig c{};
    c.seed = seed.empty() ? "PAD-4F9A" : seed;
    c.timbre = static_cast<lucent::PadTimbre>(timbre % 4);
    c.min_hz = min_hz;
    c.max_hz = max_hz;
    c.step_sec = step_sec;
    c.note_count = notes;
    c.attack_sec = attack;
    c.release_sec = release;
    c.warmth_hz = warmth_hz;
    return lucent::PadSynth::sanitized(c);
}

void ensure_sched_locked() {
    if (!g_sched) {
        g_sched = std::make_unique<lucent::SchedulerEngine>(g_db);
    }
}

std::string serialize_reminder(const lucent::ReminderEvent& ev) {
    std::ostringstream oss;
    oss << clean_field(ev.id) << "|"
        << clean_field(ev.source_id) << "|"
        << (ev.is_habit ? 1 : 0) << "|"
        << clean_field(ev.title) << "|"
        << clean_field(ev.tiny_action) << "|"
        << clean_field(ev.launch_target) << "|"
        << static_cast<int>(ev.strictness) << "|"
        << static_cast<int>(ev.bucket) << "|"
        << ev.duration_minutes << "|"
        << clean_field(ev.pad.seed) << "|"
        << static_cast<int>(ev.pad.timbre) << "|"
        << clean_field(ev.trigger_reason) << "|"
        << ev.fire_epoch_s;
    return oss.str();
}

} // namespace

extern "C" {

JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nativeInitDb(JNIEnv* env, jclass, jstring jpath) {
    std::lock_guard<std::mutex> lock(g_mu);
    const std::string path = from_jstring(env, jpath);
    if (g_db.is_open()) return JNI_TRUE;
    const bool ok = g_db.open(path, /*seed_if_empty=*/false);
    ensure_sched_locked();
    if (ok) {
        g_cache.load_from_store(g_db);
        g_sched->set_reset_hour(g_db.load_settings().daily_reset_hour);
        g_sched->sync_from_store(now_epoch());
    }
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nativeRandomSeed(JNIEnv* env, jclass) {
    return env->NewStringUTF(lucent::PadSynth::random_seed().c_str());
}

JNIEXPORT jfloatArray JNICALL
Java_com_lucent_app_LucentCore_nativeComputeMotifNorms(
    JNIEnv* env, jclass,
    jstring jseed, jint timbre, jfloat min_hz, jfloat max_hz,
    jfloat step_sec, jint notes, jfloat attack, jfloat release, jfloat warmth_hz) {
    auto cfg = make_pad_cfg(from_jstring(env, jseed), timbre, min_hz, max_hz, step_sec, notes, attack, release, warmth_hz);
    auto motif = lucent::PadSynth::compute_motif(cfg);
    jfloatArray arr = env->NewFloatArray(static_cast<jsize>(motif.size()));
    std::vector<jfloat> norms(motif.size());
    for (size_t i = 0; i < motif.size(); ++i) norms[i] = motif[i].norm;
    env->SetFloatArrayRegion(arr, 0, static_cast<jsize>(norms.size()), norms.data());
    return arr;
}

JNIEXPORT jshortArray JNICALL
Java_com_lucent_app_LucentCore_nativeSynthesizePadPcm16(
    JNIEnv* env, jclass,
    jstring jseed, jint timbre, jfloat min_hz, jfloat max_hz,
    jfloat step_sec, jint notes, jfloat attack, jfloat release, jfloat warmth_hz,
    jint sample_rate) {
    auto cfg = make_pad_cfg(from_jstring(env, jseed), timbre, min_hz, max_hz, step_sec, notes, attack, release, warmth_hz);
    auto pcm = lucent::PadSynth::synthesize_pcm16(cfg, sample_rate);
    jshortArray arr = env->NewShortArray(static_cast<jsize>(pcm.size()));
    env->SetShortArrayRegion(arr, 0, static_cast<jsize>(pcm.size()), reinterpret_cast<const jshort*>(pcm.data()));
    return arr;
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nativeListTasks(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    std::ostringstream oss;
    for (const auto& t : g_db.list_tasks()) {
        oss << clean_field(t.id) << "|"
            << clean_field(t.start_time) << "|"
            << clean_field(t.end_time) << "|"
            << t.duration_minutes << "|"
            << clean_field(t.title) << "|"
            << clean_field(t.tiny_action) << "|"
            << clean_field(t.launch_target) << "|"
            << static_cast<int>(t.strictness) << "|"
            << static_cast<int>(t.bucket) << "|"
            << clean_field(t.pad.seed) << "|"
            << static_cast<int>(t.pad.timbre) << "|"
            << (t.completed ? 1 : 0) << "|"
            << (t.active ? 1 : 0) << "|"
            << clean_field(t.status) << "\n";
    }
    return env->NewStringUTF(oss.str().c_str());
}

JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nativeUpsertTask(
    JNIEnv* env, jclass,
    jstring jid, jstring jstart, jint dur_min, jstring jtitle, jstring jtiny,
    jstring jlaunch, jint strictness, jint bucket, jstring jseed, jint timbre) {
    std::lock_guard<std::mutex> lock(g_mu);
    const std::string id = from_jstring(env, jid);
    // Editing keeps what this screen does not show (repeat rule, date, one-day changes, allowed apps)
    const auto existing = id.empty() ? std::nullopt : g_db.get_task(id);
    lucent::TaskBlock t = existing.value_or(lucent::TaskBlock{});
    t.id = id.empty() ? lucent::SqliteStore::generate_id("t") : id;
    t.start_time = from_jstring(env, jstart);
    if (!existing.has_value()) {
        // A new block runs the next time its start comes round
        const int64_t at = lucent::SchedulerEngine::next_epoch_for_hhmm(t.start_time, static_cast<int64_t>(std::time(nullptr)));
        if (at > 0) t.start_date = lucent::day_key(lucent::local_day_of(at));
    }
    t.end_time = lucent::SchedulerEngine::compute_end_hhmm(t.start_time, dur_min);
    t.duration_minutes = dur_min;
    t.title = from_jstring(env, jtitle);
    t.tiny_action = from_jstring(env, jtiny);
    t.launch_target = from_jstring(env, jlaunch);
    t.strictness = static_cast<lucent::Strictness>(strictness);
    t.bucket = static_cast<lucent::LifeBucket>(bucket);
    if (!existing.has_value()) t.pad = g_db.load_settings().default_pad;
    t.pad.seed = from_jstring(env, jseed);
    t.pad.timbre = static_cast<lucent::PadTimbre>(timbre % 4);
    return g_db.upsert_task(t) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nativeDeleteTask(JNIEnv* env, jclass, jstring jid) {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_db.delete_task(from_jstring(env, jid)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nativeCompleteTask(JNIEnv* env, jclass, jstring jid, jboolean completed) {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_db.set_task_completed(from_jstring(env, jid), completed == JNI_TRUE) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nativeParkOpenWorkTasks(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    for (const auto& t : g_db.list_tasks()) {
        if (!t.completed && t.bucket == lucent::LifeBucket::Work) {
            g_db.set_task_status(t.id, "parked_tomorrow");
        }
    }
    ensure_sched_locked();
    g_sched->stop_active();
    auto set = g_db.load_settings();
    set.off_duty = true;
    g_db.save_settings(set);
    return JNI_TRUE;
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nativeListShelves(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    std::ostringstream oss;
    for (const auto& s : g_db.list_shelf_items()) {
        oss << clean_field(s.id) << "|"
            << static_cast<int>(s.kind) << "|"
            << clean_field(s.title) << "|"
            << s.est_minutes << "|"
            << clean_field(s.energy_level) << "|"
            << clean_field(s.progress_cursor) << "|"
            << clean_field(s.launch_target) << "|"
            << clean_field(s.tiny_action) << "\n";
    }
    return env->NewStringUTF(oss.str().c_str());
}

JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nativeUpsertShelf(
    JNIEnv* env, jclass,
    jstring jid, jint kind, jstring jtitle, jint est_min, jstring jenergy,
    jstring jprogress, jstring jlaunch, jstring jtiny) {
    std::lock_guard<std::mutex> lock(g_mu);
    lucent::ShelfItem s{};
    s.id = from_jstring(env, jid);
    if (s.id.empty()) s.id = lucent::SqliteStore::generate_id("s");
    s.kind = static_cast<lucent::ShelfKind>(kind);
    s.title = from_jstring(env, jtitle);
    s.est_minutes = est_min;
    s.energy_level = from_jstring(env, jenergy);
    s.progress_cursor = from_jstring(env, jprogress);
    s.launch_target = from_jstring(env, jlaunch);
    s.tiny_action = from_jstring(env, jtiny);
    return g_db.upsert_shelf_item(s) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nativeDeleteShelf(JNIEnv* env, jclass, jstring jid) {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_db.delete_shelf_item(from_jstring(env, jid)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nativeAdvanceShelf(JNIEnv* env, jclass, jstring jid) {
    std::lock_guard<std::mutex> lock(g_mu);
    return env->NewStringUTF(g_db.advance_shelf_progress(from_jstring(env, jid)).c_str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nativeListHabits(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    std::ostringstream oss;
    for (const auto& h : g_db.list_habits()) {
        oss << clean_field(h.id) << "|"
            << clean_field(h.title) << "|"
            << clean_field(h.tiny_action) << "|"
            << clean_field(h.launch_target) << "|"
            << static_cast<int>(h.trigger_type) << "|"
            << clean_field(h.trigger_spec) << "|"
            << clean_field(h.pad.seed) << "|"
            << static_cast<int>(h.pad.timbre) << "\n";
    }
    return env->NewStringUTF(oss.str().c_str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nativeNextAlarm(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const auto nxt = g_sched->next_scheduled_reminder(now_epoch());
    if (!nxt.has_value()) return env->NewStringUTF("");
    return env->NewStringUTF(serialize_reminder(*nxt).c_str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nativeFireAnchor(JNIEnv* env, jclass, jint trigger_type, jboolean ignore_cooldown) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    auto evs = g_sched->fire_anchor_event(
        static_cast<lucent::TriggerType>(trigger_type), now_epoch(), ignore_cooldown == JNI_TRUE);
    if (evs.empty()) return env->NewStringUTF("");
    return env->NewStringUTF(serialize_reminder(evs.front()).c_str());
}

JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nativeStartTask(JNIEnv* env, jclass, jstring jid, jboolean tiny_5m) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const bool ok = g_sched->start_task(from_jstring(env, jid), tiny_5m == JNI_TRUE, now_epoch());
    if (ok) {
        auto set = g_db.load_settings();
        set.off_duty = false;
        g_db.save_settings(set);
    }
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nativeStartAdHoc(
    JNIEnv* env, jclass, jstring jtitle, jstring jtiny, jstring jlaunch, jint bucket, jint dur_min, jboolean tiny_5m) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    auto set = g_db.load_settings();
    g_sched->start_ad_hoc(
        from_jstring(env, jtitle), from_jstring(env, jtiny), from_jstring(env, jlaunch),
        static_cast<lucent::LifeBucket>(bucket), lucent::Strictness::L1_Gentle,
        dur_min, set.default_pad, tiny_5m == JNI_TRUE, now_epoch());
}

JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nativeTickSession(JNIEnv*, jclass, jint dt_sec) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    auto res = g_sched->tick(dt_sec, now_epoch());
    return res.soft_block_ended ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nativeExtendSession(JNIEnv*, jclass, jint mins) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    g_sched->extend_minutes(mins);
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nativeTogglePause(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    if (g_sched->session().running) g_sched->pause();
    else g_sched->resume();
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nativeCompleteActive(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    g_sched->complete_active();
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nativeGetSession(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const auto& s = g_sched->session();
    std::ostringstream oss;
    oss << (s.active ? 1 : 0) << "|"
        << (s.running ? 1 : 0) << "|"
        << (s.tiny_mode ? 1 : 0) << "|"
        << (s.soft_ended ? 1 : 0) << "|"
        << clean_field(s.task_id) << "|"
        << clean_field(s.title) << "|"
        << clean_field(s.tiny_action) << "|"
        << clean_field(s.launch_target) << "|"
        << static_cast<int>(s.bucket) << "|"
        << static_cast<int>(s.strictness) << "|"
        << s.remaining_seconds << "|"
        << s.total_seconds;
    return env->NewStringUTF(oss.str().c_str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nativeBuildSightlineCue(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const auto set = g_db.load_settings();
    return env->NewStringUTF(g_sched->build_sightline_cue(now_epoch(), set.off_duty).c_str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nativeLoadSettings(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    const auto s = g_db.load_settings();
    std::ostringstream oss;
    oss << (s.testing_mode ? 1 : 0) << "|"
        << (s.sightline_enabled ? 1 : 0) << "|"
        << (s.off_duty ? 1 : 0) << "|"
        << clean_field(s.default_pad.seed) << "|"
        << static_cast<int>(s.default_pad.timbre) << "|"
        << s.default_pad.min_hz << "|"
        << s.default_pad.max_hz << "|"
        << s.default_pad.step_sec << "|"
        << s.default_pad.note_count << "|"
        << s.default_pad.attack_sec << "|"
        << s.default_pad.release_sec << "|"
        << s.default_pad.warmth_hz;
    return env->NewStringUTF(oss.str().c_str());
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nativeSaveSettings(
    JNIEnv* env, jclass,
    jboolean testing_mode, jboolean sightline, jboolean off_duty,
    jstring jseed, jint timbre, jfloat min_hz, jfloat max_hz, jfloat step_sec,
    jint notes, jfloat attack, jfloat release, jfloat warmth_hz) {
    std::lock_guard<std::mutex> lock(g_mu);
    auto s = g_db.load_settings();
    s.testing_mode = (testing_mode == JNI_TRUE);
    s.sightline_enabled = (sightline == JNI_TRUE);
    s.off_duty = (off_duty == JNI_TRUE);
    s.default_pad = make_pad_cfg(from_jstring(env, jseed), timbre, min_hz, max_hz, step_sec, notes, attack, release, warmth_hz);
    g_db.save_settings(s);
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nativeListServiceGroups(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    const auto set = g_db.load_settings();
    const std::string day_b = lucent::SqliteStore::compute_day_bucket(now_epoch(), set.daily_reset_hour);
    std::ostringstream oss;
    for (const auto& g : g_db.list_service_groups()) {
        const int used_min = static_cast<int>(g_db.compute_used_seconds(g.id, day_b) / 60);
        const int lim_min = std::max(0, g.daily_limit_sec / 60);
        oss << clean_field(g.id) << "|"
            << clean_field(g.name) << "|"
            << clean_field(g.links_summary) << "|"
            << used_min << "|"
            << lim_min << "|"
            << (g.exempt_when_on_task ? 1 : 0) << "\n";
    }
    return env->NewStringUTF(oss.str().c_str());
}

JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nativeUpsertServiceGroup(
    JNIEnv* env, jclass, jstring jid, jstring jname, jstring jlinks, jint limit_min) {
    std::lock_guard<std::mutex> lock(g_mu);
    lucent::ServiceGroup g{};
    g.id = from_jstring(env, jid);
    if (g.id.empty()) g.id = lucent::SqliteStore::generate_id("svc");
    g.name = from_jstring(env, jname);
    g.links_summary = from_jstring(env, jlinks);
    if (g.links_summary.empty()) g.links_summary = g.name;
    g.daily_limit_sec = std::max(0, static_cast<int>(limit_min)) * 60;
    g.reset_hour_local = g_db.load_settings().daily_reset_hour;
    return g_db.upsert_service_group(g) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nativeDeleteServiceGroup(JNIEnv* env, jclass, jstring jid) {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_db.delete_service_group(from_jstring(env, jid)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nativeAddUsageMinutes(JNIEnv* env, jclass, jstring jsvc_id, jint mins) {
    std::lock_guard<std::mutex> lock(g_mu);
    const std::string sid = from_jstring(env, jsvc_id);
    if (sid.empty() || mins <= 0) return JNI_FALSE;
    const auto set = g_db.load_settings();
    const int64_t now_s = now_epoch();
    const std::string day_b = lucent::SqliteStore::compute_day_bucket(now_s, set.daily_reset_hour);
    const int64_t used_s = g_db.compute_used_seconds(sid, day_b);
    const int64_t base = now_s + used_s + 60;
    return g_db.add_usage_span({
        lucent::SqliteStore::generate_id("sp"), sid, "android", day_b, base, base + static_cast<int64_t>(mins) * 60, false
    }) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nativeGetTelemetrySummary(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    const auto set = g_db.load_settings();
    const std::string day_b = lucent::SqliteStore::compute_day_bucket(now_epoch(), set.daily_reset_hour);
    const auto t = g_db.load_telemetry(day_b);
    std::ostringstream oss;
    oss << t.mouse_meters_today << "|"
        << t.keystrokes_today << "|"
        << t.clicks_today << "|"
        << t.shipped_blocks_total << "|"
        << t.focus_seconds_today;
    return env->NewStringUTF(oss.str().c_str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nativeEvaluateGuard(JNIEnv* env, jclass, jstring jtarget) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const std::string raw = from_jstring(env, jtarget);
    const lucent::GuardTarget tgt = lucent::GuardEngine::target_from_query(raw);

    const auto set = g_db.load_settings();
    const std::string day_b = lucent::SqliteStore::compute_day_bucket(now_epoch(), set.daily_reset_hour);
    const auto services = g_db.list_service_groups();
    std::unordered_map<std::string, int64_t> used_sec;
    for (const auto& g : services) {
        used_sec[g.id] = g_db.compute_used_seconds(g.id, day_b);
    }
    const auto rules = g_db.list_category_rules();
    const auto dec = lucent::GuardEngine::evaluate(
        tgt, g_sched->session(), services, used_sec, rules, g_cache, false);
    std::ostringstream oss;
    oss << (dec.verdict == lucent::GuardVerdict::Allow ? "ALLOW" : "BLOCK")
        << "|" << clean_field(dec.source)
        << "|" << static_cast<int>(dec.confidence * 100.0f)
        << "|" << clean_field(dec.reason)
        << "|" << clean_field(raw);
    return env->NewStringUTF(oss.str().c_str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nativeListCache(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    std::ostringstream oss;
    oss << g_cache.hit_rate_percent() << "|" << g_cache.size() << "\n";
    for (const auto& e : g_cache.list_entries(12)) {
        oss << e.context_cluster << "|" << e.target << "|"
            << (e.verdict == lucent::GuardVerdict::Allow ? "allow" : "block")
            << "|" << e.source << "\n";
    }
    return env->NewStringUTF(oss.str().c_str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nativeExportCoachMarkdown(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    const auto set = g_db.load_settings();
    const std::string day_b = lucent::SqliteStore::compute_day_bucket(now_epoch(), set.daily_reset_hour);
    const auto tel = g_db.load_telemetry(day_b);
    const auto tasks = g_db.list_tasks();
    const auto exits = g_db.list_emergency_exits(10);
    std::ostringstream oss;
    oss << "# Lucent Coach Digest\n\n"
        << "## Summary\n"
        << "- Active focus today: " << (tel.focus_seconds_today / 60) << " min\n"
        << "- Completed blocks: " << tel.shipped_blocks_total << "\n\n"
        << "## Scheduled Blocks (" << tasks.size() << ")\n";
    if (tasks.empty()) {
        oss << "- None scheduled.\n";
    } else {
        for (const auto& t : tasks) {
            oss << "- " << t.start_time << " [" << (t.completed ? "x" : (t.active ? "*" : " ")) << "] "
                << t.title << " (" << lucent::strictness_label(t.strictness) << ")\n";
        }
    }
    oss << "\n## Emergency Exits (" << exits.size() << ")\n";
    if (exits.empty()) {
        oss << "- None recorded.\n";
    } else {
        for (const auto& ex : exits) {
            oss << "- " << ex.timestamp << " " << ex.task_title << ": \"" << ex.justification << "\"\n";
        }
    }
    return env->NewStringUTF(oss.str().c_str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nativeBuildHydrogenAppealJson(
    JNIEnv* env, jclass, jstring jtask, jstring jdod, jstring jrebuttal, jfloat prior_conf) {
    const std::string body = lucent::GeminiClient::build_hydrogen_appeal_request(
        from_jstring(env, jtask), from_jstring(env, jdod), from_jstring(env, jrebuttal), prior_conf);
    return env->NewStringUTF(body.c_str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nativeBuildGuardDecisionJson(
    JNIEnv* env, jclass, jstring jtask, jstring jdod, jstring jurl, jstring jtitle) {
    const std::string body = lucent::GeminiClient::build_guard_decision_request(
        from_jstring(env, jtask), from_jstring(env, jdod), from_jstring(env, jurl), from_jstring(env, jtitle));
    return env->NewStringUTF(body.c_str());
}

} // extern "C"
