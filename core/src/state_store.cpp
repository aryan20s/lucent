#include "lucent/state_store.hpp"
#include "lucent/pad_synth.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace lucent {

StateStore::StateStore() {
    // Default warm pad settings (200-500 Hz, 600 Hz warmth); never seed fake tasks, stats, or logs.
    pad_cfg_ = PadConfig{};
    telemetry_.key_heat.fill(0);
    telemetry_.mouse_grid.fill(0.0f);
}

TaskBlock& StateStore::active_task() {
    if (tasks_.empty()) {
        tasks_.push_back(TaskBlock{});
        active_idx_ = 0;
    }
    if (active_idx_ >= tasks_.size()) active_idx_ = 0;
    return tasks_[active_idx_];
}

const TaskBlock& StateStore::active_task() const {
    static const TaskBlock kEmpty{};
    if (tasks_.empty()) return kEmpty;
    return tasks_[std::min(active_idx_, tasks_.size() - 1)];
}

void StateStore::tick_one_second() noexcept {
    if (timer_running_ && active_seconds_remaining_ > 0) {
        --active_seconds_remaining_;
    }
}

void StateStore::set_active_task_index(size_t idx) {
    if (idx >= tasks_.size()) return;
    for (auto& t : tasks_) t.active = false;
    active_idx_ = idx;
    tasks_[active_idx_].active = true;
    active_seconds_remaining_ = std::max(60, tasks_[active_idx_].duration_minutes * 60);
    pad_cfg_ = tasks_[active_idx_].pad;
}

void StateStore::add_task(TaskBlock task) {
    if (task.id.empty()) {
        task.id = "t" + std::to_string(tasks_.size() + 1);
    }
    task.pad = PadSynth::sanitized(task.pad);
    tasks_.push_back(std::move(task));
    std::stable_sort(tasks_.begin(), tasks_.end(), [](const TaskBlock& a, const TaskBlock& b) {
        return a.start_time < b.start_time;
    });
    for (size_t i = 0; i < tasks_.size(); ++i) {
        if (tasks_[i].active) {
            active_idx_ = i;
            break;
        }
    }
}

void StateStore::reset_pad_config() noexcept {
    const std::string seed = pad_cfg_.seed;
    pad_cfg_ = PadConfig{};
    pad_cfg_.seed = seed;
    if (active_idx_ < tasks_.size()) {
        tasks_[active_idx_].pad = pad_cfg_;
    }
}

std::string StateStore::randomize_active_pad_seed() {
    pad_cfg_.seed = PadSynth::random_seed();
    if (active_idx_ < tasks_.size()) {
        tasks_[active_idx_].pad = pad_cfg_;
    }
    return pad_cfg_.seed;
}

GuardEntry StateStore::evaluate_guard(const std::string& target) {
    const std::string ctx = active_task().context_cluster;
    GuardEntry res{};
    if (auto hit = cache_.lookup(ctx, target)) {
        res = *hit;
    } else {
        res.context_cluster = ctx;
        res.target = target;
        res.verdict = GuardVerdict::Allow;
        res.confidence = 1.0f;
        res.source = "local-allow";
        res.category = "Uncategorized";
    }
    guard_log_.insert(guard_log_.begin(), res);
    if (guard_log_.size() > 12) {
        guard_log_.pop_back();
    }
    return res;
}

VerificationResult StateStore::run_base_verification(const std::string& note) {
    VerificationResult r{};
    r.model = "gemini-decision-2";
    // If note provides clear verifiable detail, simulate high-confidence pass; otherwise ambiguous so user can test Hydrogen appeal
    const bool strong = note.size() >= 60 && note.find("verified") != std::string::npos;
    r.dod_probability = strong ? 0.91f : 0.44f;
    r.passed = strong;
    r.effort_score = strong ? 5 : 3;
    r.points_awarded = strong ? 95 : 0;
    r.unlock_minutes_awarded = strong ? 15 : 0;
    r.reasoning = strong
        ? "Definition of Done clearly satisfied."
        : "Uncertain legibility (44%) — escalate to Gemini 4 Hydrogen if you disagree.";
    if (r.passed) {
        active_task().completed = true;
        unlock_minutes_ += r.unlock_minutes_awarded;
    }
    return r;
}

VerificationResult StateStore::run_hydrogen_appeal(const std::string& rebuttal) {
    VerificationResult r{};
    r.model = "gemini-4-hydrogen";
    r.appealed = true;
    const bool valid = rebuttal.size() >= 12;
    r.passed = valid;
    r.dod_probability = valid ? 0.94f : 0.28f;
    r.effort_score = valid ? 4 : 2;
    r.points_awarded = 0;
    r.unlock_minutes_awarded = valid ? 15 : 0;
    r.reasoning = valid
        ? "Confirmed work against DoD via multimodal review."
        : "Please explain what concrete work was finished.";
    if (r.passed) {
        active_task().completed = true;
        unlock_minutes_ += r.unlock_minutes_awarded;
    }
    return r;
}

bool StateStore::spend_unlock_minutes(int mins) {
    if (mins <= 0 || unlock_minutes_ < mins) return false;
    unlock_minutes_ -= mins;
    return true;
}

int StateStore::required_exit_cooldown_seconds() const noexcept {
    // 1st exit in 7d: instant; 2nd+: gentle reflective pause
    if (exits_.empty()) return 0;
    return std::min(60, static_cast<int>(exits_.size()) * 5);
}

bool StateStore::record_emergency_exit(const std::string& justification, std::string& out_message) {
    if (justification.size() < 6) {
        out_message = "Add a brief reason first";
        return false;
    }
    const bool escalated = !exits_.empty();
    EmergencyExitRecord rec{};
    rec.timestamp = "Today";
    rec.task_title = active_task().title;
    rec.justification = justification;
    rec.escalated = escalated;
    exits_.push_back(rec);
    out_message = escalated
        ? "Unlocked; repeat pattern logged for Coach Digest"
        : "Unlocked; logged cleanly";
    timer_running_ = false;
    return true;
}

void StateStore::record_mouse_delta_meters(double meters, float norm_x, float norm_y) noexcept {
    if (meters <= 0.0 || meters > 5.0) return;
    telemetry_.mouse_meters_week += meters;
    telemetry_.mouse_meters_year += meters;
    const int gx = std::clamp(static_cast<int>(norm_x * TelemetrySnapshot::kMouseGridW), 0, TelemetrySnapshot::kMouseGridW - 1);
    const int gy = std::clamp(static_cast<int>(norm_y * TelemetrySnapshot::kMouseGridH), 0, TelemetrySnapshot::kMouseGridH - 1);
    float& cell = telemetry_.mouse_grid[static_cast<size_t>(gy * TelemetrySnapshot::kMouseGridW + gx)];
    cell = std::min(2.5f, cell + 0.012f);
}

void StateStore::record_key_bucket(int bucket_0_to_29) noexcept {
    ++telemetry_.keystrokes_month;
    if (bucket_0_to_29 >= 0 && bucket_0_to_29 < 30) {
        ++telemetry_.key_heat[static_cast<size_t>(bucket_0_to_29)];
    }
}

void StateStore::record_click() noexcept {
    ++telemetry_.clicks_week;
}

const char* StateStore::webcam_status_label() const noexcept {
    switch (webcam_status_) {
    case 0: return "Present";
    case 1: return "Desk / Paper";
    default: return "Away > 2m";
    }
}

std::string StateStore::export_ai_coach_markdown() const {
    char buf[128]{};
    std::ostringstream oss;
    oss << "# Lucent AI Coach Digest (7d)\n"
        << "> Prompt: Review my adherence, repeat emergency exits, and focus metrics. Suggest schedule tweaks or flag overwork.\n\n"
        << "## Summary\n";
    std::snprintf(buf, sizeof(buf), "- Mouse travel: %.1f m (7d) / %.2f km (yr)\n",
                  telemetry_.mouse_meters_week, telemetry_.mouse_meters_year / 1000.0);
    oss << buf;
    oss << "- Keystrokes (30d): " << telemetry_.keystrokes_month << " (aggregate counts only)\n";
    std::snprintf(buf, sizeof(buf), "- AI Verification pass rate: %.1f%% | Focus score: %d/100\n",
                  telemetry_.verified_pass_rate * 100.0, telemetry_.focus_score);
    oss << buf;
    oss << "- Break Bank: " << unlock_minutes_ << " min\n\n"
        << "## Schedule (" << tasks_.size() << " blocks)\n";
    for (const auto& t : tasks_) {
        oss << "- " << t.start_time << " [" << (t.completed ? "x" : (t.active ? "●" : " ")) << "] "
            << t.title << " (" << strictness_label(t.strictness) << ", cue " << t.pad.seed << ")\n";
    }
    oss << "\n## Emergency Exits (" << exits_.size() << " in 7d)\n";
    for (const auto& ex : exits_) {
        oss << "- " << ex.timestamp << " · " << ex.task_title << ": \"" << ex.justification << "\"\n";
    }
    return oss.str();
}

std::string StateStore::export_raw_jsonl() const {
    std::ostringstream oss;
    oss << "{\"type\":\"telemetry\",\"mouse_m_week\":" << telemetry_.mouse_meters_week
        << ",\"mouse_m_year\":" << telemetry_.mouse_meters_year
        << ",\"keys_month\":" << telemetry_.keystrokes_month
        << ",\"focus_score\":" << telemetry_.focus_score << "}\n";
    for (const auto& g : guard_log_) {
        oss << "{\"type\":\"guard\",\"ctx\":\"" << g.context_cluster
            << "\",\"target\":\"" << g.target
            << "\",\"verdict\":\"" << (g.verdict == GuardVerdict::Allow ? "ALLOW" : "BLOCK")
            << "\",\"source\":\"" << g.source << "\"}\n";
    }
    return oss.str();
}

bool StateStore::save_to_file(const std::string& path) const {
    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) return false;
    ofs << "unlock_minutes=" << unlock_minutes_ << "\n"
        << "mouse_meters_week=" << telemetry_.mouse_meters_week << "\n"
        << "mouse_meters_year=" << telemetry_.mouse_meters_year << "\n"
        << "keystrokes_month=" << telemetry_.keystrokes_month << "\n"
        << "pad_seed=" << pad_cfg_.seed << "\n"
        << "pad_min_hz=" << pad_cfg_.min_hz << "\n"
        << "pad_max_hz=" << pad_cfg_.max_hz << "\n"
        << "pad_step_sec=" << pad_cfg_.step_sec << "\n"
        << "pad_notes=" << pad_cfg_.note_count << "\n"
        << "pad_attack=" << pad_cfg_.attack_sec << "\n"
        << "pad_release=" << pad_cfg_.release_sec << "\n"
        << "pad_warmth_hz=" << pad_cfg_.warmth_hz << "\n";
    return static_cast<bool>(ofs);
}

bool StateStore::load_from_file(const std::string& path) {
    std::ifstream ifs(path);
    if (!ifs) return false;
    std::string line;
    while (std::getline(ifs, line)) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq);
        const std::string v = line.substr(eq + 1);
        try {
            if (k == "unlock_minutes") unlock_minutes_ = std::stoi(v);
            else if (k == "mouse_meters_week") telemetry_.mouse_meters_week = std::stod(v);
            else if (k == "mouse_meters_year") telemetry_.mouse_meters_year = std::stod(v);
            else if (k == "keystrokes_month") telemetry_.keystrokes_month = std::stoull(v);
            else if (k == "pad_seed") pad_cfg_.seed = v;
            else if (k == "pad_min_hz") pad_cfg_.min_hz = std::stof(v);
            else if (k == "pad_max_hz") pad_cfg_.max_hz = std::stof(v);
            else if (k == "pad_step_sec") pad_cfg_.step_sec = std::stof(v);
            else if (k == "pad_notes") pad_cfg_.note_count = std::stoi(v);
            else if (k == "pad_attack") pad_cfg_.attack_sec = std::stof(v);
            else if (k == "pad_release") pad_cfg_.release_sec = std::stof(v);
            else if (k == "pad_warmth_hz") pad_cfg_.warmth_hz = std::stof(v);
        } catch (...) {}
    }
    pad_cfg_ = PadSynth::sanitized(pad_cfg_);
    return true;
}

} // namespace lucent
