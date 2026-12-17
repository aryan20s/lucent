#pragma once

#include "lucent/decision_cache.hpp"
#include "lucent/types.hpp"

#include <string>
#include <vector>

namespace lucent {

class StateStore {
public:
    StateStore();

    // Focus session control
    TaskBlock& active_task();
    const TaskBlock& active_task() const;
    int active_seconds_remaining() const noexcept { return active_seconds_remaining_; }
    bool timer_running() const noexcept { return timer_running_; }
    void set_timer_running(bool r) noexcept { timer_running_ = r; }
    void tick_one_second() noexcept;
    void set_active_task_index(size_t idx);
    size_t active_task_index() const noexcept { return active_idx_; }

    // Schedule / Tasks
    const std::vector<TaskBlock>& tasks() const noexcept { return tasks_; }
    std::vector<TaskBlock>& tasks() noexcept { return tasks_; }
    void add_task(TaskBlock task);

    // Global default pad tuning (synced with UI Tune dropdown)
    PadConfig& pad_config() noexcept { return pad_cfg_; }
    const PadConfig& pad_config() const noexcept { return pad_cfg_; }
    void reset_pad_config() noexcept;
    std::string randomize_active_pad_seed();

    // Contextual Guard & Cache
    DecisionCache& cache() noexcept { return cache_; }
    const DecisionCache& cache() const noexcept { return cache_; }
    GuardEntry evaluate_guard(const std::string& target);
    const std::vector<GuardEntry>& recent_guard_log() const noexcept { return guard_log_; }

    // Verification & Appeals
    VerificationResult run_base_verification(const std::string& note);
    VerificationResult run_hydrogen_appeal(const std::string& rebuttal);

    // Guilt-Free Break Bank (non-punitive — zero point penalties or fragile streaks)
    int unlock_minutes() const noexcept { return unlock_minutes_; }
    bool spend_unlock_minutes(int mins);

    // Escalating Emergency Exits
    const std::vector<EmergencyExitRecord>& emergency_exits() const noexcept { return exits_; }
    int recent_exit_count() const noexcept { return static_cast<int>(exits_.size()); }
    int required_exit_cooldown_seconds() const noexcept;
    bool record_emergency_exit(const std::string& justification, std::string& out_message);

    // Telemetry updates (privacy-safe aggregates only)
    TelemetrySnapshot& telemetry() noexcept { return telemetry_; }
    const TelemetrySnapshot& telemetry() const noexcept { return telemetry_; }
    void record_mouse_delta_meters(double meters, float norm_x, float norm_y) noexcept;
    void record_key_bucket(int bucket_0_to_29) noexcept;
    void record_click() noexcept;

    // Webcam desk status (0=Present, 1=Desk/Paper, 2=Away)
    int webcam_status() const noexcept { return webcam_status_; }
    void set_webcam_status(int s) noexcept { webcam_status_ = s % 3; }
    const char* webcam_status_label() const noexcept;

    // Exports (ready to paste/upload into Antigravity / Gemini for coaching)
    std::string export_ai_coach_markdown() const;
    std::string export_raw_jsonl() const;

    // Simple lightweight local persistence
    bool save_to_file(const std::string& path) const;
    bool load_from_file(const std::string& path);

private:
    std::vector<TaskBlock> tasks_;
    size_t active_idx_ = 0;
    int active_seconds_remaining_ = 0;
    bool timer_running_ = false;

    PadConfig pad_cfg_{};
    DecisionCache cache_{};
    std::vector<GuardEntry> guard_log_;

    int unlock_minutes_ = 0;

    std::vector<EmergencyExitRecord> exits_;
    TelemetrySnapshot telemetry_{};
    int webcam_status_ = 0;
};

} // namespace lucent
