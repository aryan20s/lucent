#pragma once

#include "activity_watcher_win.hpp"
#include "audio_mute_win.hpp"
#include "audio_win.hpp"
#include "guard_overlay_win.hpp"
#include "lucent/activity.hpp"
#include "lucent/terrain.hpp"
#include "lucent/categories.hpp"
#include "lucent/text_edit.hpp"
#include "lucent/decision_cache.hpp"
#include "lucent/guard_engine.hpp"
#include "lucent/planner.hpp"
#include "lucent/scheduler.hpp"
#include "lucent/sqlite_store.hpp"
#include "platform_win.hpp"
#include "reopen_win.hpp"
#include "startup_win.hpp"
#include "terminals_win.hpp"
#include "reminder_overlay_win.hpp"
#include "sightline_pill_win.hpp"
#include "telemetry_win.hpp"
#include "text_run_cache.hpp"

#include <d2d1_1.h>
#include <d3d11.h>
#include <dwrite.h>
#include <dxgi1_5.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <initializer_list>
#include <memory>
#include <span>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace lucent::win {

enum class NavPage : int {
    Today = 0,
    Schedule = 1,
    Shelves = 2,
    Stats = 3,
    Settings = 4
};

enum class ModalKind : int {
    None = 0,
    NewBlock = 1,
    NewHabit = 2,
    NewShelfItem = 3,
    EditShelf = 4,
    PauseBlock = 5,
    BarrierTriage = 6,
    ShutdownRitual = 7,
    EmergencyExit = 8,
    CalibrateMouse = 9,
    ConfirmClearData = 10,
    EditCategoryRule = 12,
    CountIdle = 16, // what counts without input
    Terminals = 17, // which apps are terminals, and which programs in them are shells
    ProgressGoals = 13,
    GuardAppeal = 14,
    QuitLucent = 15
};

enum class SliderId : int {
    None = 0,
    PitchMin,
    PitchMax,
    Speed,
    Notes,
    Attack,
    Tail,
    Warmth
};

enum class TextFieldId : int {
    None = 0,
    BlockTitle,
    BlockTime,
    BlockTiny,
    BlockLaunch,
    ShelfTitle,
    ShelfTiny,
    ShelfLaunch,
    ShelfProgress,
    ShelfName,
    LimitMins,
    ExitReason,
    MouseCpiInput,
    ActivityFilter,
    CategorySearch,
    CatRuleName,
    CatName,
    AppealReason,
    BlockDuration, // composer: custom length in minutes
    RepeatEvery,   // composer: "Repeat every N"
    RepeatCount,   // composer: "Ends after N times"
    QuickTitle,    // calendar quick add
    QuickStep,
    Capture,       // add something to do, and its first step
    CaptureStep,
    PlanStep,      // Plan Today: the missing first step of something chosen
    PauseNote,
    PlanTime,      // Plan Today: the time of something chosen
    PlanMinutes,   // and its length, when it is none of the usual ones
    BlockDescription, // several lines
    HoursFrom,     // Settings: the hours tasks are planned in
    HoursTo,
    HeroStep,      // the running block's checklist: a step for now
    // Match rules, match and except of each kind, consecutive (app_window_rules.cpp)
    RuleExe,
    RuleNotExe,
    RuleTitle,
    RuleNotTitle,
    RuleUrl,
    RuleNotUrl,
    RulePackage,
    RuleNotPackage,
    // Combinations, consecutive: exe, title, URL and package of each
    RuleSet0 = 900,
    TerminalApps = 960,
    TerminalShells,
    // The steps of a task being written, consecutive (app_window_steps.cpp)
    Step0 = 1000
};

struct HitButton {
    D2D1_RECT_F rect{};
    uint64_t hash = 0;
    std::function<void()> on_click;
    bool enabled = true;
};

struct HitSlider {
    D2D1_RECT_F rect{};
    SliderId id = SliderId::None;
    float min_val = 0.0f;
    float max_val = 1.0f;
    bool is_dual = false;
};

struct HitField {
    D2D1_RECT_F rect{};
    TextFieldId id = TextFieldId::None;
};

class AppWindow {
public:
    // Shows the window of a Lucent already running on the real database.
    // False when none answered (still starting, or already shutting down).
    static bool activate_running_instance();

    // The database, opened by the constructor. Without it nothing is saved, so the app must not run.
    bool database_open() const noexcept { return db_.is_open(); }
    bool retry_database() { return open_database(db_path_); }
    std::wstring database_problem() const; // what to tell the user

    explicit AppWindow(bool use_memory_db = false);
    ~AppWindow();

    bool create(HINSTANCE hInstance, int nCmdShow);
    int run();
    void keep_open(int quick_restarts); // comes back if it is killed, when Settings allows

    // Automated visual QA capture
    bool run_visual_qa(const std::wstring& out_dir);
    // Real GPU FPS benchmark (uncapped DXGI Flip-Discard Present(0) on actual local GPU)
    bool run_gpu_benchmark(const std::wstring& out_file);

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp);

    // Hardware D3D11 + Direct2D 1.1 + DXGI 1.2 Flip-Model pipeline (zero per-frame allocations)
    bool create_d2d_resources();
    bool ensure_gpu_resources();
    void discard_gpu_resources();
    bool resize_swapchain(UINT w_px, UINT h_px);
    void ensure_map_lines(float w_dip, float h_dip);
    void rebuild_backdrop_bitmap(float w_dip, float h_dip);
    void rebuild_heatmap_bitmap(bool clicks);

    // System Tray (close-to-tray with ZERO GPU rendering in background)
    void init_tray_icon();
    void remove_tray_icon();
    void hide_to_tray();
    void restore_from_tray();
    void show_tray_menu();
    static HICON create_lucent_icon();

    void reload_cache();
    void refresh_service_usage_cache();
    void refresh_activity_summary();
    void store_current_activity();
    void refresh_progress_summary();
    void reclassify_and_refresh();
    void persist_settings();
    void persist_telemetry();
    void flush_dirty_state(bool finalize_open_intervals);
    void sample_activity_and_guard(bool from_win_event);
    void under_ours_idle(int64_t now_s, const std::string& day_b);
    // Keeps what was blocked and why (Statistics, Coach Digest): one record until it was away for a minute.
    void record_block(const std::string& key, BlockRecord rec);
    void dispatch_guard_check(const GuardTarget& tgt); // Tier 3, for the running block
    void handle_guard_shield_action(const GuardShieldEvent& ev, GuardShieldAction act);
    void sync_browser_guard_policy();
    // Runs `then` now, or, when `held` by a strict block, opens Emergency Exit and runs it once that ends
    // the block. Closing the dialog drops it.
    void after_block(bool held, std::function<void()> then);
    // The two cases: anything that would end a Lockdown block early, and starting something else during
    // a Focused or Lockdown block.
    void when_unlocked(std::function<void()> then);
    void start_task_session(const std::string& task_id, bool tiny, const std::string& launch, bool show_today = false);
    void start_session(std::function<bool()> start, const std::string& launch, bool show_today = false);
    void toggle_pause();
    void request_quit();
    void quit_now();
    void restart(); // closes and opens again at once, with the new version when there is one
    void quit_for(bool until_tomorrow); // Lucent reopens in the tray after an hour or at the daily reset
    int64_t next_reset_s() const;
    // The usage check-in waiting for an answer ("" / 0: none); the browser extension shows it in-tab.
    void set_pending_checkin(const std::string& service_id, int mark);
    void answer_checkin(const std::string& service_id, int mark);
    void process_browser_actions();
    void refresh_gemini_key_status();
    void reload_allowed(const std::string& task_id); // the task's whitelist changed in the store
    void open_guard_appeal_modal(const GuardShieldEvent& ev);
    void submit_guard_appeal();
    struct PendingAppealResult;
    void approve_appeal(const PendingAppealResult& res);
    void leave_appeal(); // back to the app or page it was about
    void submit_emergency_exit();
    void set_input_stats(bool on);
    bool open_database(const std::string& path);
    void dispatch_async_gemini_check(const std::string& ctx, const std::string& description, const std::string& step,
                                     const GuardTarget& tgt);
    void dispatch_async_helium_exit_reflection(int64_t exit_row_id,
                                                 const std::string& task_title,
                                                 const std::string& justification,
                                                 const std::vector<EmergencyExitRecord>& prior_exits);
    void process_completed_gemini_results();
    void set_activity_tracking(bool on); // Settings switch and the empty Activity cards
    void save_window_geometry();
    void update_window_title();
    bool animations_enabled() const noexcept;
    void on_one_second_tick();
    bool step_animations(float dt);
    void request_redraw() noexcept { dirty_ = true; }
    void switch_page(NavPage p);
    void open_modal(ModalKind m, bool keep_edit_state = false);
    void open_edit_task(const TaskBlock& t);
    void open_edit_habit(const HabitTrigger& h);
    void open_edit_shelf(const ShelfItem& s);
    void open_edit_shelf_list(const Shelf& s);
    void delete_shelf_list(const Shelf& s);
    const Shelf* shelf_list(int id) const;
    int editing_shelf_list() const; // the id being edited, or -1 for a new one
    // One button per list, sharing the row while their names fit, else flowing onto more rows
    std::vector<D2D1_RECT_F> shelf_choice_rects(float l, float y, float r, bool fill);
    float draw_shelf_choices(float l, float y, float r, bool fill, int selected, const char* id_prefix, std::function<void(int)> on_select);
    void open_edit_category_rule(const CategoryRule& r);
    // Categorizes one app or site from the activity lists: its own rule if there is one, else a new one.
    void open_quick_categorize(const std::string& label, bool is_site,
                               const std::string& current_cat, LifeBucket current_bucket);
    void close_modal();
    void dispatch_reminders(const std::vector<ReminderEvent>& evs);
    void show_next_queued_reminder();
    void handle_reminder_action(const ReminderEvent& ev, ReminderAction act);
    void refresh_sightline();

    // Plan Today, the To Do list and the prompts (app_window_plan.cpp)
    struct PlanPick {
        std::string id;
        int minutes = 25;
        int64_t at = 0; // a time set by hand
    };
    int64_t logical_today(int64_t now_s) const; // the day by the daily reset, not midnight
    void open_plan(bool cover, const std::string& pick = {}); // cover: over the whole screen
    void close_plan();
    void check_plan_window();
    void refresh_plan();
    const PlanItem* plan_item(const std::string& id) const;
    void ask_plan_step();
    bool save_plan_step();
    void plan_toggle(const std::string& id);
    void plan_commit(bool start);
    void plan_done(); // today is planned, or taken off
    void take_day_off();
    void draw_plan(float w, float h);
    float draw_plan_rows(float l, float y, float r);
    bool plan_key(WPARAM vk, bool shift);
    float capture_h() const;
    void draw_capture(float l, float y, float r);
    void draw_item_lines(float l, float mid, float r, const PlanItem& it, std::wstring_view no_step);
    void capture_enter(bool from_button = false);
    void scroll_into_view(float top, float bottom); // after the focus moved, once
    void drop_item(const PlanItem& item);
    void refresh_todo();
    float todo_card_h(float w);
    void draw_todo_card(D2D1_RECT_F c);

    // Steps and the checklist (app_window_steps.cpp)
    static bool is_step_field(TextFieldId id) noexcept;
    std::wstring* step_field_buffer(TextFieldId id);
    void load_steps(const std::string& first, const std::string& more);
    void steps_tail();
    std::vector<std::string> typed_steps() const;
    void focus_step(size_t i);
    void paste_steps(size_t at, const std::vector<std::string>& lines);
    bool steps_key(WPARAM vk, bool ctrl, bool shift);
    float draw_steps_editor(float l, float y, float r, bool required, bool heading);
    bool shows_checklist() const noexcept;
    float check_row_height(const ChecklistItem& item, float w);
    float hero_field_h(float w);
    float checklist_card_h(float w);
    void draw_checklist_card(D2D1_RECT_F c);
    void draw_check_box(float l, float y, bool on, D2D1_COLOR_F off);
    void add_hero_steps(const std::string& typed);
    float step_line_height(const std::string& step, float w);
    float step_lines_height(const std::vector<std::string>& steps, float w);
    void draw_step_lines(float l, float y, float r, const std::vector<std::string>& steps);
    static float steps_button_w(bool narrow) noexcept { return narrow ? 40.0f : 72.0f; }
    void draw_steps_button(D2D1_RECT_F r, const std::string& id, size_t n, bool narrow);
    void edit_plan_item(const PlanItem& item);
    void start_item(const PlanItem& item, bool tiny);
    void start_next(const NextUp& n, bool tiny);
    void finish_block(bool done);
    void undo_finish(); // completed by accident: it goes on
    void mark_not_done(const TaskBlock& t, const std::string& day);
    void count_shipped(int by);
    void cancel_block(); // it was started by accident
    void open_block_from(const ShelfItem& item); // New Block, filled in from a free-time suggestion
    void pause_for(int minutes);
    void open_pause(); // asks for the next step first
    bool on_day_off() const noexcept { return settings_.off_duty && days_off_.today; }
    int hour_quits_per_day() const; // fewer once a daily limit is reached
    void resume_focus();
    bool parking_costs_a_day() const noexcept; // Park & Close before enough work today
    std::wstring next_day_off_text() const;
    void show_prompt(PromptCard card, std::vector<std::pair<std::wstring, std::function<void()>>> buttons);
    void on_prompt(int button);
    void free_time();
    void prompt_block_end();
    void prompt_paused();
    void prompt_what_next();
    void prompt_start_something(bool after_break);
    void take_missed(MissedRemindersResult missed);
    void load_waiting();   // what nobody had answered when Lucent was closed
    void save_waiting();   // the same, and breaks, Utility Access and "In 30 Minutes"; writes only what changed
    void start_waiting();  // the next block that waited for the last one to end
    bool start_reminder(const ReminderEvent& ev, bool tiny, bool over_strict);
    void woke_up(int64_t now_s, int64_t since_s);
    void prompt_missed();
    void prompt_due(const std::vector<PlanItem>& due);
    void start_due(const PlanItem& item, bool tiny);
    void plan_time_edited();
    void plan_minutes_edited();
    void load_task_hours();
    void task_hours_edited();
    void offer_prompts(int64_t now_s, uint32_t idle_s, int passed_s = 1, bool asleep = false);
    std::wstring* active_field_buffer();
    void cycle_modal_field(bool reverse = false);
    // Returns the first problem in the open dialog; `field`, if given, receives the field to fix.
    std::wstring validate_active_modal(TextFieldId* field = nullptr) const;
    // Dialog footer keyboard focus: Left/Right between buttons, Enter/Space to press.
    bool route_footer_key(WPARAM vk);
    void submit_active_modal();
    void perform_undo();
    std::string build_real_coach_digest() const;

    enum ButtonStyle : int {
        kBtn = 0,
        kBtnPrimary = 1,    // the main action, one at most
        kBtnDelete = 3,     // carries out a deletion
        kBtnOn = 5,         // the chosen segment
        kBtnDeleteSoft = 6, // leads to a deletion
        kBtnQuiet = 7,      // in list rows: no box
        kBtnSeg = 8,        // a segment not chosen
        kBtnAdd = 9         // "+ New Block…", at the end of its list
    };
    struct RowButton {
        std::wstring label;
        const char* id = "";
        int style = kBtn;
        std::function<void()> on_click;
        bool enabled = true;
    };

    void render(bool uncapped_present = false);
    void draw_sidebar(float sb_w, float h);
    void draw_nav_icon(NavPage p, float cx, float cy, D2D1_COLOR_F col);
    float draw_page_title(D2D1_RECT_F view, float y, std::wstring_view title, std::wstring_view sub = {}, std::vector<RowButton> actions = {});
    float draw_page_today(D2D1_RECT_F view, float y);
    void refresh_today();
    static float card_pad(float w) noexcept { return w < 460.0f ? 16.0f : 28.0f; } // only the smallest window gets less
    float draw_headline(float l, float y, float r, std::wstring_view above, std::wstring_view title, std::wstring_view below);
    void now_buttons(std::vector<RowButton>& left, std::vector<RowButton>& right);
    float now_card_h(float w);
    void draw_now_card(D2D1_RECT_F c);
    float suggestion_h(float w);
    void draw_suggestion_card(D2D1_RECT_F c);
    static std::string shelf_item_details(const ShelfItem& i, bool with_progress);
    static std::vector<std::string> block_steps(const TaskBlock& t);
    static float list_end(D2D1_RECT_F c, float needs);
    float blocks_card_h(float w);
    void draw_blocks_card(D2D1_RECT_F c);
    float draw_page_schedule(D2D1_RECT_F view, float y);

    // Schedule calendar (app_window_calendar.cpp): toolbar, Day/Week/Month grids, side panel,
    // quick add, the "this day or all days" question, and the mini month picker.
    struct CalItem {
        size_t task = 0;       // index into tasks_
        Occurrence o{};
        bool done = false;     // completed on the logical day it starts
        int lane = 0;
        int lanes = 1;
        std::wstring title_w;  // preformatted wide title
        std::wstring span_w;   // preformatted wide "HH:MM – HH:MM"
        std::wstring start_w;  // preformatted wide "HH:MM"
    };
    struct CalEventHit {
        D2D1_RECT_F rect{};        // clipped to the visible grid
        D2D1_RECT_F full{};        // the whole block, for its resize edge
        int day_idx = 0;
        int item_idx = 0;
    };
    struct CalSelection {
        std::string task_id;
        int64_t series_day = 0;
        int64_t day = 0;
    };
    enum class CalDragMode : int { None = 0, Create, Move, Resize };
    struct CalDrag {
        CalDragMode mode = CalDragMode::None;
        bool moved = false;
        float x0 = 0.0f, y0 = 0.0f;
        float m0 = 0.0f;           // grid minute under the press
        int day_idx = 0;           // column pressed
        std::string task_id;
        Occurrence o{};
        int new_start = 0, new_end = 0, new_dur = 0;
        int64_t new_day = 0;
        bool pending = false;      // dropped, waiting for "this day or all days"
    };
    enum class CalScopeKind : int { Move = 0, Resize, Delete };
    struct CalScope {
        bool open = false;
        CalScopeKind kind = CalScopeKind::Move;
        std::string task_id;
        std::wstring title;
        std::wstring question;
        D2D1_RECT_F place_at{};
        std::function<void()> one;
        std::function<void()> all;
    };
    struct CalQuickAdd {
        bool open = false;
        int64_t day = 0;
        int start = 0, end = 0;
        int bucket = 0;
        D2D1_RECT_F ghost{};       // the dashed block it adds, in screen space
    };
    // Mini month picker: the calendar range, or a date field of the block composer.
    enum class MiniMonthTarget : int { CalendarRange = 0, FirstDay, UntilDay, DueDay };
    struct MiniMonth {
        bool open = false;
        MiniMonthTarget target = MiniMonthTarget::CalendarRange;
        int64_t month_first = 0;   // first day of the month shown
        int64_t selected = 0;
        D2D1_RECT_F anchor{};
        D2D1_RECT_F rect{};
    };
    void cal_visible_range(int64_t& first, int& n) const;
    void cal_ensure_items(int64_t first, int n, int64_t now_s);
    const CalItem* cal_find_item(const CalSelection& s, int* day_idx = nullptr) const;
    std::wstring cal_range_label() const;
    float draw_cal_toolbar(D2D1_RECT_F view, float y, bool docked);
    void draw_cal_grid(D2D1_RECT_F card, int64_t first, int n, int64_t today, int64_t now_s);
    // A line through text drawn by draw_cap() with the same arguments: something finished
    void draw_strike(std::wstring_view s, float l, float y, float r, IDWriteTextFormat* fmt, D2D1_COLOR_F col);
    void draw_cal_event(D2D1_RECT_F r, const CalItem& it, int64_t today, int64_t now_s, bool selected,
                        bool dragging, const std::wstring& drag_label);
    void draw_cal_month(D2D1_RECT_F card, int64_t first, int64_t today, int64_t now_s);
    void draw_cal_month_direct(D2D1_RECT_F card, int64_t first, int64_t today, int64_t now_s, bool register_hits);
    void bake_cal_month_cache();
    void draw_cal_empty(D2D1_RECT_F card);
    void draw_cal_panel(D2D1_RECT_F r, bool overlay, int64_t first, int n, int64_t today);
    // `bare`: inside the floating panel, which is a card already
    float draw_cal_planned_card(D2D1_RECT_F r, int64_t first, int n, bool bare);
    float draw_cal_habits_card(D2D1_RECT_F r, bool bare);
    float draw_cal_details_card(D2D1_RECT_F r, const CalItem& it, int64_t today, bool bare);
    void draw_cal_popovers(float w, float h);
    void draw_mini_month(float w, float h);
    void open_mini_month(MiniMonthTarget target, int64_t selected, D2D1_RECT_F anchor);
    void mini_month_pick(int64_t day);
    void cal_step(int dir);
    void cal_set_view(int view);
    void cal_go_today();
    void cal_select(const std::string& task_id, int64_t series_day, int64_t day);
    void cal_clear_selection();
    void cal_close_popovers();
    void cal_reveal_task(const std::string& task_id);
    void cal_delete_selected(D2D1_RECT_F place_at);
    void cal_ask_scope(CalScopeKind kind, const TaskBlock& t, const Occurrence& o, D2D1_RECT_F place_at,
                       std::function<void()> one, std::function<void()> all);
    // A one-day change; putting a day back where it belongs drops the change.
    void cal_set_exception(const TaskBlock& t, const Occurrence& o, int64_t day, int start, int dur, std::wstring msg);
    void cal_replace_task(const TaskBlock& before, const TaskBlock& after, const std::wstring& toast);
    void cal_quick_add_commit();
    bool cal_mouse_down(float x, float y);
    void cal_mouse_drag(float x, float y);
    void cal_mouse_up(float x, float y);
    bool cal_wheel(int delta);
    bool cal_key(WPARAM vk, bool ctrl, bool shift);
    bool popovers_take_press(float x, float y);
    float cal_minute_at(float y) const noexcept;
    float measure_text_w(std::wstring_view s, IDWriteTextFormat* fmt);
    // Right-aligned readout of separate facts, laid out as columns with a fixed gap (no "·" or space chaining)
    void draw_segments_right(const std::vector<std::wstring>& parts, float l, float y, float r, D2D1_COLOR_F col);
    float draw_text_wrapped(std::wstring_view s, float x, float y, float w, IDWriteTextFormat* fmt, D2D1_COLOR_F col);
    float measure_text_wrapped(std::wstring_view s, float w, IDWriteTextFormat* fmt);
    float draw_page_shelves(D2D1_RECT_F view, float y);
    float draw_page_stats(D2D1_RECT_F view, float y);
    float draw_page_settings(D2D1_RECT_F view, float y);
    float draw_stats_progress(D2D1_RECT_F view, float y);
    float draw_stats_activity(D2D1_RECT_F view, float y);
    float draw_timeline_card(D2D1_RECT_F view, float y);
    void draw_category_shares(D2D1_RECT_F c);
    void draw_ranked_card(D2D1_RECT_F c, bool sites);
    float blocked_h(float w) const;
    void draw_blocked_card(D2D1_RECT_F c);
    void draw_keyboard(float l, float y, float unit, float key_h);
    void draw_mouse_map(D2D1_RECT_F r, bool clicks);
    // The Categories tab (app_window_categories.cpp)
    float draw_stats_categories(D2D1_RECT_F view, float y);
    void refresh_category_usage(); // time per rule, from the last 7 days; then the view
    void refresh_category_view();  // after a search, filter or sort change
    void refresh_last_window();    // what the last window counts toward
    float draw_uncategorized_card(D2D1_RECT_F view, float y);
    float draw_rules_table(D2D1_RECT_F view, float y);
    void draw_sort_header(float l, float mid, float r, std::wstring_view label, categories::Sort key, const char* id, bool trailing);
    void show_category_rules();    // clears the search and filters
    void categorize_activity(const categories::Uncategorized& item, int bucket);
    void delete_category_rule(const CategoryRule& rule);
    // Looser limits wait (categories::split_edit), and so does turning off what limits need.
    void load_rules();
    void save_category_rule(const CategoryRule& edited);
    CategoryRule rule_from_form() const;
    const categories::RuleChange* waiting_change(const std::string& rule_id) const;
    void cancel_rule_change(const std::string& rule_id);
    void apply_waiting_changes(int64_t now_s);
    std::wstring starts_label(int64_t due_s) const; // "Fri 04:00"
    bool wait_to_turn_off(int64_t AppSettings::* due); // false: nothing to wait for, turn it off now
    float draw_waiting_change(float l, float y, float r);
    bool has_limits() const;
    void load_count_idle();
    void set_count_idle(const categories::CountIdle& list);
    void load_terminals();
    void set_terminals(const terminals::Config& c);
    void show_terminal_lists(const terminals::Lists& l); // in the dialog's fields
    terminals::Lists typed_terminals() const;
    void refresh_terminal_preview();
    float draw_stats_input(D2D1_RECT_F view, float y);
    // Progress statistics, one function per card (each returns the y below it)
    float draw_progress_kpis(D2D1_RECT_F view, float y);
    float draw_momentum_card(D2D1_RECT_F c);
    std::vector<std::wstring> momentum_readout(bool& highlighted) const;
    void draw_consistency_strip(D2D1_RECT_F strip);
    void draw_momentum_chart(D2D1_RECT_F chart, float label_y);
    void draw_bar_segments(D2D1_RECT_F full_bar, float total_h, const std::array<int64_t, 3>& seg_v);
    struct LegendItem {
        std::wstring_view name;
        D2D1_COLOR_F col{};
        std::wstring value;
    };
    static float legend_h(size_t n, float w);
    void draw_legend(float l, float y, float r, std::span<const LegendItem> items);
    static float balance_h(float w);
    float draw_balance_card(D2D1_RECT_F c);
    static float text_rows_h(size_t n, float w);
    float draw_highlights_card(D2D1_RECT_F at); // `at`: its left, right and top
    float draw_recent_sessions_card(D2D1_RECT_F view, float y);
    void draw_scrollbar(D2D1_RECT_F view);
    void draw_toast(float w, float h);

    // Dialogs: one function per ModalKind says what is in it; draw_modal() lays it out and scrolls it (app_window_modals.cpp).
    struct DialogSpec {
        std::wstring title;
        const char* close_id = "";
        bool brief = false;                                 // a short message, in a narrower box
        std::function<void()> on_close = {};                // default: close_modal()
        std::function<float(float l, float y, float r)> body = {}; // draws from y down, and returns its bottom
        std::vector<RowButton> left = {}, right = {};       // at the bottom: right holds the main action, then Cancel
        bool narrow = false;                                // as narrow as a brief one, with the gaps of a form
    };
    struct FormOption {
        std::wstring name, details, button;
        const char* id = "";
        int style = kBtn;
        std::function<void()> on_click;
        bool enabled = true;
    };
    void draw_modal(float w, float h);
    DialogSpec dialog_spec();
    DialogSpec dialog_block();
    DialogSpec dialog_habit();
    DialogSpec dialog_shelf_item();
    DialogSpec dialog_shelf_list();
    DialogSpec dialog_pause();
    DialogSpec dialog_adjust();
    DialogSpec dialog_shutdown();
    DialogSpec dialog_emergency_exit();
    DialogSpec dialog_quit();
    DialogSpec dialog_calibrate_mouse();
    DialogSpec dialog_confirm_clear();
    DialogSpec dialog_category_rule();
    DialogSpec dialog_count_idle();
    DialogSpec dialog_terminals();
    DialogSpec dialog_progress_goals();
    DialogSpec dialog_guard_appeal();
    RowButton cancel_button(const char* id);
    float form_label(float l, float y, float r, std::wstring_view text, std::wstring_view aside = {});
    float form_heading(float l, float y, float r, std::wstring_view text, std::wstring_view aside = {});
    float form_note(float l, float y, float r, std::wstring_view text);
    float form_text(float l, float y, float r, std::wstring_view text);
    float form_error(float l, float y, float r, std::wstring_view text, float gap = 12.0f); // nothing when there is none
    float form_field(float l, float y, float r, std::wstring_view label, TextFieldId id, const std::wstring& value, std::wstring_view placeholder);
    float form_choice(float l, float y, float r, std::wstring_view label, std::initializer_list<std::wstring_view> labels, int selected, const char* id_prefix, std::function<void(int)> on_select);
    float form_target(float l, float y, float r, TextFieldId id, std::wstring& value, std::wstring_view placeholder, const char* browse_id);
    float form_sound(float l, float y, float r);
    float form_options(float l, float y, float r, std::initializer_list<FormOption> options);
    float draw_block_form(float l, float y, float r);
    float draw_block_days(float l, float y, float r);
    float draw_block_time(float l, float y, float r);
    float draw_block_options(float l, float y, float r);
    float draw_shelf_item_form(float l, float y, float r);
    float draw_rule_form(float l, float y, float r);
    void draw_strictness_help();
    // Block composer state: the repeat rule, dates and length it describes, and its live hints.
    RepeatRule composer_rule() const;
    int composer_start_min() const;   // -1 when the start time is not HH:MM
    int composer_duration() const;    // -1 when not 5 to 480 min
    void set_composer_duration(int minutes);
    void draw_duration_choices(float l, float y, float r); // the usual lengths, or one typed
    TaskBlock composer_preview() const;
    void set_composer_repeat_kind(int kind);
    void open_new_block(int64_t day, int start_min, int dur, int bucket, const std::wstring& title);
    std::wstring in_block_desc_;
    int64_t default_new_block_day() const;
    void refresh_composer_hints();
    // A field-like button that opens a picker: label on the left, ▾ on the right.
    void draw_dropdown_button(D2D1_RECT_F r, std::wstring_view label, const char* id, std::function<void()> on_click);
    // A numeric input shown as a selected segment, with a unit after the number ("10 times").
    void draw_suffix_field(D2D1_RECT_F r, TextFieldId id, std::wstring_view value, std::wstring_view suffix);
    // Match rules, shared by the limit, block and category dialogs (app_window_rules.cpp)
    static bool is_rule_field(TextFieldId id) noexcept;
    static bool is_app_rule_field(TextFieldId id) noexcept;
    std::wstring* rule_field_buffer(TextFieldId id);
    void set_rule_fields(const MatchRules& r);
    MatchRules rule_fields() const;                    // the fields shown, tidied
    std::vector<TextFieldId> shown_rule_fields() const; // top to bottom
    // The open dialog's first rule problem; `field`, if given, receives the field to fix.
    RulesProblem rule_fields_problem(TextFieldId* field = nullptr) const;
    void load_rule_activity();
    void refresh_rules_state();                        // problem and preview, when a field changed
    float draw_rules_editor(float l, float y, float r);
    float draw_rule_sets(float l, float y, float r, bool& first);
    float draw_rules_preview(float l, float y, float r);
    void draw_rule_input(D2D1_RECT_F r, TextFieldId id, const wchar_t* placeholder);
    void show_add_rule_menu(D2D1_RECT_F anchor);
    // Recent apps under an app field: a suggestion list, the field itself is always typed in.
    struct AppSuggest {
        bool open = false;
        bool typing = false;    // narrowed to the entry being typed
        TextFieldId field = TextFieldId::None;
        int highlighted = -1;
        int first = 0;          // top row shown
        D2D1_RECT_F anchor{};
        D2D1_RECT_F rect{};
    };
    void open_app_suggestions(TextFieldId id, bool typing);
    void close_app_suggestions();
    std::vector<const WindowTime*> app_suggestions();
    void pick_app_suggestion(const std::string& app);
    void rule_text_edited();
    std::string typed_app_entry();
    bool app_suggestions_key(WPARAM vk);
    bool app_suggestions_press(float x, float y);
    bool app_suggestions_wheel(int delta);
    void draw_app_suggestions(float h);
    struct FieldLayout {
        std::wstring text;
        float room = 0.0f;
        Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
        float w = 0.0f, h = 0.0f; // the text's own size
        float x = 0.0f, y = 0.0f; // where it was drawn
    };
    void field_text_changed(); // after any edit of the focused field
    text_edit::State& edit_state(); // edit_ for the focused field: its end when focus has just moved there
    void caret_to_end();
    void select_all_text();
    size_t field_position(TextFieldId id, float x, float y) const;
    bool field_edit_key(WPARAM vk, bool ctrl, bool shift);
    size_t field_max_length() const;
    FieldLayout& field_layout(TextFieldId id, const std::wstring& value, float room);
    float rule_field_height(TextFieldId id, float width, float one_line_h);
    static bool field_wraps(TextFieldId id) noexcept; // long text goes on on the next line, and the field grows
    float wrapped_field_height(TextFieldId id, const std::wstring& value, float width, float one_line_h, float pad = 16.0f, float trail = 0.0f);
    bool caret_on_edge_line(bool top); // the first or last line of the focused field
    float rule_field_trail(TextFieldId id) const; // room for the recent-apps chevron
    std::wstring reset_time_label() const;
    // Nobody at the keyboard, but what is in front counts without input, or a limited site plays in the browser:
    // watching is using it.
    LiveWindowSnapshot while_watching(LiveWindowSnapshot away, int64_t now_s);
    std::vector<CategoryRule> rules_in_force() const; // without the limits Park & Close lifts
    // A box to tick with its label, and a note under it. Returns the bottom.
    float form_check(float l, float y, float r, std::wstring_view label, std::wstring_view note, bool on, const char* id, std::function<void()> on_click);
    bool over_text_field(float x, float y) const;
    // Segmented control: equal shares of `row`, or as wide as each label needs when a label would not fit one.
    // Button ids are id_prefix + index.
    void draw_segmented(D2D1_RECT_F row, std::span<const std::wstring_view> labels, int selected, const char* id_prefix, std::function<void(int)> on_select);
    void draw_segmented(D2D1_RECT_F row, std::initializer_list<std::wstring_view> labels, int selected, const char* id_prefix, std::function<void(int)> on_select) {
        draw_segmented(row, std::span<const std::wstring_view>(labels.begin(), labels.size()), selected, id_prefix, std::move(on_select));
    }
    float segmented_w(std::span<const std::wstring_view> labels);
    float segmented_w(std::initializer_list<std::wstring_view> labels) { return segmented_w(std::span<const std::wstring_view>(labels.begin(), labels.size())); }

    struct KpiCard {
        std::wstring label;
        std::wstring value;
        D2D1_COLOR_F value_col{};
        std::wstring meta;        // optional right-aligned note beside the label
        D2D1_COLOR_F meta_col{};
        float bar_ratio = -1.0f;  // < 0: no progress bar
        float target_tick = -1.0f; // > 0: goal marker on the bar
        D2D1_COLOR_F bar_col{};
    };
    // KPI cards in one row, or two columns below wrap_below_w. Returns the y after the grid.
    float draw_kpi_grid(D2D1_RECT_F view, float y, std::span<const KpiCard> cards, float wrap_below_w);
    void draw_scroll_thumb(D2D1_RECT_F track, float scroll, float content, float viewport,
                           float min_thumb, bool dragging);
    // Runs do_delete, then offers Undo in a toast; restore runs if the user undoes.
    void delete_with_undo(const std::wstring& toast, std::function<void()> do_delete,
                          std::function<void()> restore);

    // Drawing primitives. Lengths are measured to what one sees: draw_cap and friends place capitals, not line boxes.
    void fill_rrect(D2D1_RECT_F r, float rad, D2D1_COLOR_F col);
    void draw_card(D2D1_RECT_F r);
    void draw_panel(D2D1_RECT_F r);
    void clear_map(float l, float mid, float w);
    void draw_field_box(D2D1_RECT_F r, bool focus = false);
    void draw_line(float l, float r, float y);
    void draw_dot(float l, float mid, D2D1_COLOR_F col);
    void draw_bar(D2D1_RECT_F r, float ratio, D2D1_COLOR_F col);
    void draw_pill(D2D1_RECT_F r, std::wstring_view txt, D2D1_COLOR_F col);
    float pill_w(std::wstring_view txt);
    void draw_text(std::wstring_view s, D2D1_RECT_F r, IDWriteTextFormat* fmt, D2D1_COLOR_F col);
    float draw_cap(std::wstring_view s, float l, float y, float r, IDWriteTextFormat* fmt, D2D1_COLOR_F col);
    void draw_mid(std::wstring_view s, float l, float mid, float r, IDWriteTextFormat* fmt, D2D1_COLOR_F col);
    float draw_wrapped_cap(std::wstring_view s, float l, float y, float r, IDWriteTextFormat* fmt, D2D1_COLOR_F col);
    float wrapped_cap_h(std::wstring_view s, float w, IDWriteTextFormat* fmt);
    void draw_two_lines(float l, float mid, float r, std::wstring_view name, std::wstring_view lead, D2D1_COLOR_F lead_col, std::wstring_view details);
    float draw_message(float l, float y, float r, std::wstring_view msg, int severity); // 0=info, 1=warn, 2=error, 3=positive
    float message_h(std::wstring_view msg, float w);
    float draw_empty(float l, float y, float r, std::wstring_view title, std::wstring_view desc,
                     std::wstring_view action = {}, const char* id = "", std::function<void()> on_action = {});
    static constexpr float kEmptyTextH = 31.0f, kEmptyH = kEmptyTextH + 28.0f + 32.0f; // without and with its button
    float button_w(std::wstring_view label);
    void draw_button(D2D1_RECT_F r, std::wstring_view label, const char* id, int style, std::function<void()> on_click, bool enabled = true);
    void draw_button_dyn(D2D1_RECT_F r, std::wstring_view label, const std::string& id, int style, std::function<void()> on_click, bool enabled = true);
    float button_row(float l, float y, float r, std::vector<RowButton> left, std::vector<RowButton> right, bool draw = true);
    void draw_remove(float right, float mid, const std::string& id, std::function<void()> on_click);
    void draw_undo(float right, float mid, const std::string& id, std::function<void()> on_click);
    // Takes the clicks of a small icon, with its hover and focus; returns its color.
    D2D1_COLOR_F icon_button(D2D1_RECT_F r, const std::string& id, std::function<void()> on_click);
    // `trail` keeps that much of the right end free for a control of its own.
    void draw_text_input(D2D1_RECT_F r, TextFieldId id, const std::wstring& value, std::wstring_view placeholder, float trail = 0.0f);
    void draw_switch(float right, float mid, bool on, const std::string& id, std::function<void()> on_click);
    static constexpr float kSliderH = 35.0f, kTuneH = 32.0f + 4.0f * (20.0f + kSliderH);
    void draw_slider_track(float l, float cy, float r, float from, float to);
    void draw_slider_knob(float x, float cy);
    void draw_single_slider(float l, float y, float r, SliderId id, std::wstring_view label, std::wstring_view value_str, float val, float lo, float hi);
    void draw_dual_pitch_slider(float l, float y, float r, const PadConfig& cfg);
    void draw_tune(float l, float y, float r, PadConfig& cfg);

    void on_mouse_move(float x, float y);
    void on_mouse_down(float x, float y);
    void on_mouse_up(float x, float y);
    void on_mouse_leave();
    void on_mouse_wheel(int delta);
    void on_key_down(WPARAM vk);
    void on_char(wchar_t ch);
    void update_slider_from_x(SliderId id, float x, const HitSlider& hs);
    void play_pad_preview(const PadConfig& cfg);
    void show_toast(const std::wstring& msg, bool with_undo = false);
    // Renders one frame and saves it from the render target (not the screen, so it works on a
    // locked or remote session).
    bool save_window_png(const std::wstring& path);
    bool readback_target_png(const std::wstring& path);
    D2D1_RECT_F clip_hit_rect(D2D1_RECT_F r) const noexcept;

    static uint64_t hash_id(const char* s, size_t len) noexcept;
    static uint64_t hash_cstr(const char* s) noexcept {
        uint64_t h = 14695981039346656037ULL;
        if (!s) return h;
        for (; *s; ++s) {
            h ^= static_cast<uint8_t>(*s);
            h *= 1099511628211ULL;
        }
        return h;
    }
    float hover_amount(uint64_t hk) const noexcept {
        if (hover_anim_.empty()) return 0.0f;
        const auto it = hover_anim_.find(hk);
        return (it != hover_anim_.end()) ? it->second : 0.0f;
    }
    static std::wstring to_wide(const std::string& utf8);
    static std::wstring format_mmss(int secs);
    static std::wstring format_meters(double m);
    static std::wstring format_count(uint64_t n);
    static const wchar_t* strict_word(Strictness s) noexcept;

    HWND hwnd_ = nullptr;
    HINSTANCE hinst_ = nullptr;
    float dpi_ = 96.0f;
    bool wts_registered_ = false;
    bool qa_mode_ = false;
    bool memory_db_ = false;  // QA and benchmark runs never answer for the real app
    std::wstring qa_capture_path_; // non-empty: render() saves the finished frame here before Present
    bool qa_capture_ok_ = false;
    bool in_tray_ = false;
    bool quitting_ = false;
    bool maximize_on_show_ = false; // started in the tray, maximized before
    reopen::Watcher watcher_;
    reopen::NewVersion new_version_; // another lucent.exe has taken this one's place
    bool tray_added_ = false;
    HICON tray_icon_ = nullptr;

    // D3D11 + Direct2D 1.1 + DXGI 1.2 Flip-Model resources
    Microsoft::WRL::ComPtr<ID2D1Factory1> d2d_factory_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_;
    Microsoft::WRL::ComPtr<ID3D11Device> d3d_dev_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3d_ctx_;
    Microsoft::WRL::ComPtr<ID2D1Device> d2d_dev_;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> dc_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapchain_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> target_bmp_;
    bool allow_tearing_ = false;
    UINT swap_w_ = 0;
    UINT swap_h_ = 0;

    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_; // every surface is one flat colour
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> backdrop_bmp_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> modal_page_bmp_;
    struct ModalPageKey {
        bool valid = false;
        UINT w_px = 0, h_px = 0;
        NavPage page = NavPage::Today;
        uint64_t data_gen = 0;
        float scroll_y = 0.0f;
        float page_anim = 0.0f;
        bool off_duty = false;
        bool sess_active = false;
        int sess_rem = 0;
        int cal_view = 0;
        int64_t cal_anchor = kNoDay;
        float cal_scroll_y = 0.0f;
        bool cal_has_sel = false;
        bool cal_overview = false;
        int stats_mode = 0, stats_range = 0, stats_tab = 0;
        int shelf_tab = 0;
        int64_t clock_min = 0;
        bool scrim_baked = false;
        float scrim_split_x = 0.0f;
        bool operator==(const ModalPageKey&) const = default;
    } modal_page_key_{};
    bool modal_scrim_baked_ = false;
    float modal_scrim_split_x_ = 0.0f;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> cal_month_bmp_;
    struct CalMonthKey {
        bool valid = false;
        UINT w_px = 0, h_px = 0;
        float left = 0.0f, top = 0.0f, right = 0.0f, bottom = 0.0f;
        uint64_t data_gen = 0;
        int64_t first = 0, today = 0, anchor = kNoDay;
        int64_t clock_min = 0;
        float dpi = 0.0f;
        bool off_duty = false;
        bool operator==(const CalMonthKey&) const = default;
    } cal_month_key_{};
    bool cal_month_pending_bake_ = false;
    CalMonthKey cal_month_pending_key_{};
    D2D1_RECT_F cal_month_pending_card_{};
    int64_t cal_month_pending_now_s_ = 0;
    D2D1_RECT_F cal_month_bmp_dip_{};
    Microsoft::WRL::ComPtr<ID2D1StrokeStyle> dash_stroke_; // dashed outline of a block being added
    float backdrop_w_ = 0.0f;
    float backdrop_h_ = 0.0f;
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> undo_arrow_, map_lines_, map_strong_; // the map, for windows up to map_w_ by map_h_
    float map_w_ = 0.0f, map_h_ = 0.0f;
    terrain::Calm map_calm_{};
    bool backdrop_off_duty_ = false;
    bool backdrop_plan_ = false; // no sidebar behind Plan Today

    // Smooth GPU thermal mouse heatmap textures (Move + Clicks, 256x144 BGRA, zero per-frame blur!)
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> move_heat_bmp_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> click_heat_bmp_;
    bool move_heat_dirty_ = true;
    bool click_heat_dirty_ = true;

    // By role; sizes are set in create_d2d_resources
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_timer_, fmt_page_, fmt_h1_, fmt_h2_, fmt_h2_center_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_body_, fmt_body_bold_, fmt_body_right_, fmt_body_mid_, fmt_body_bold_mid_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_nav_, fmt_nav_bold_;                        // sidebar and calendar headings
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_small_, fmt_small_right_, fmt_small_mid_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_fine_, fmt_fine_right_, fmt_fine_mid_, fmt_fine_bold_, fmt_fine_bold_mid_; // details and buttons in rows
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_label_, fmt_small_center_; // 13 semibold: labels and buttons
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_wrap_small_, fmt_wrap_body_, fmt_wrap_h2_, fmt_wrap_h1_;
    TextRunCache text_cache_;

    // Real engines
    std::string db_path_;
    SqliteStore db_;
    SchedulerEngine sched_;
    Planner planner_{db_, sched_};
    DecisionCache guard_cache_;
    std::shared_ptr<const DecisionCache> browser_cache_; // what the browser listener reads
    uint64_t browser_cache_rev_ = 0;
    ActivityTracker activity_tracker_;
    GuardEngine guard_engine_;
    WindowsTelemetry win_tel_;
    ActivityWatcherWin activity_watcher_;
    AudioPlayer audio_;
    AppAudioMuter audio_muter_;
    SightlinePillWindow sightline_;
    ReminderOverlayWindow reminder_win_;
    GuardOverlayWindow guard_overlay_;
    std::deque<ReminderEvent> pending_reminders_;
    std::vector<ReminderEvent> after_this_; // chosen to start by themselves, one after another
    std::string saved_waiting_, saved_after_this_, saved_prompts_;
    uint64_t tick_ms_ = 0;       // up to when the seconds have been counted; includes sleep
    int64_t ticked_s_ = 0;       // the clock then
    int64_t last_seen_s_ = 0;    // as saved: reminders are looked for from here after a restart
    HPOWERNOTIFY power_note_ = nullptr;
    bool starts_with_windows_ = false;

    AppSettings settings_{};
    SqliteStore::PersistedTelemetry telemetry_{};
    std::vector<TaskBlock> tasks_;
    std::vector<HabitTrigger> habits_;
    std::vector<Shelf> shelf_lists_;  // the user's lists, in order
    std::vector<ShelfItem> shelves_;  // the items on all of them
    std::vector<CategoryRule> category_rules_;
    std::vector<categories::RuleChange> rule_changes_;
    categories::CountIdle count_idle_;
    std::wstring count_idle_names_ = L"None";
    terminals::Config terminals_;
    std::wstring terminal_names_;
    std::array<std::wstring, 2> in_terminals_{}; // the dialog: terminals, shells
    std::string terminals_key_;                  // what the preview was made for, and when
    uint64_t terminals_ms_ = 0;
    std::vector<std::pair<std::wstring, std::wstring>> terminal_rows_; // an open terminal, and what runs in it
    terminals::Config terminals_after_;          // as saving would leave it
    std::string terminals_because_;
    std::optional<std::vector<OpenTerminal>> qa_terminals_;
    std::vector<EmergencyExitRecord> exits_;
    std::unordered_map<std::string, int64_t> service_used_sec_;
    ActivitySummary activity_summary_{};
    ProgressSummary progress_summary_{};
    LiveWindowSnapshot live_snap_{};
    ForegroundInfo live_fg_{};
    bool telemetry_dirty_ = false;
    int periodic_flush_sec_ = 0;
    int activity_ui_refresh_sec_ = 0;
    uint32_t prev_idle_sec_ = 0;

    // Guard enforcement & async Gemini worker state
    HWND last_shielded_hwnd_ = nullptr;
    HWND last_app_hwnd_ = nullptr; // the window in front before our own card or reminder took over
    std::function<void()> after_exit_; // waits for Emergency Exit to end the strict block (after_block)
    int64_t last_shield_epoch_s_ = 0;
    std::string last_shield_key_;
    UsageCheckins checkins_;
    BlockLog block_log_;
    std::vector<BlockRecord> block_records_; // of the range and filter Statistics shows, newest first
    std::string checkin_service_id_;
    int checkin_mark_ = 0;
    bool gemini_key_available_ = false;
    struct PendingGeminiResult {
        GuardEntry entry{};
        GuardTarget target{};
        std::string task_id;
        std::string norm_key;
    };
    struct PendingExitReflection {
        int64_t exit_row_id = 0;
        std::string reflection;
    };
    struct PendingAppealResult {
        bool network_ok = false;
        bool passed = false;
        bool asked_always = false;
        bool always = false;
        std::string reasoning;
        GuardShieldEvent event{};
    };
    struct PendingGeminiFailure {
        std::string norm_key;
    };
    // Where Gemini threads leave their results. They share it and never touch the window, which may be
    // gone when an answer comes.
    struct AiInbox {
        std::mutex mu;
        bool closed = false;
        std::deque<PendingGeminiResult> completed;
        std::deque<PendingExitReflection> exit_reflections;
        std::deque<PendingAppealResult> appeals;
        std::deque<PendingGeminiFailure> failed;
        std::unordered_map<std::string, int64_t> inflight;

        // Runs `put` under the lock and wakes `target`; does nothing once the window has closed it.
        void deliver(HWND target, const std::function<void(AiInbox&)>& put);
        void close();
    };
    std::shared_ptr<AiInbox> ai_ = std::make_shared<AiInbox>();
    // Targets whose Tier 3 check failed: blocked in memory only (never cached) until a check succeeds.
    std::unordered_set<std::string> offline_blocked_;

    // High-FPS animation & dirty-driven idle state
    NavPage page_ = NavPage::Today;
    ModalKind modal_ = ModalKind::None;
    float nav_pill_y_ = 80.0f;
    float page_anim_ = 1.0f;
    float modal_anim_ = 0.0f;
    float tune_modal_anim_ = 0.0f;
    float modal_scroll_y_ = 0.0f;
    float modal_scroll_target_ = 0.0f;
    float modal_content_h_ = 0.0f; // of the open dialog; 0 until it is measured
    std::wstring dialog_err_;      // its problem, when it is time to tell it
    float modal_viewport_h_ = 0.0f;
    float prog_anim_ = 0.0f;
    float scroll_y_ = 0.0f;
    float scroll_target_ = 0.0f;
    float content_height_ = 0.0f;
    float viewport_height_ = 500.0f;
    int64_t qpc_freq_ = 1;
    int64_t last_qpc_ = 0;
    bool dirty_ = true;
    bool animating_ = false;
    uint64_t last_blink_phase_ = 0;
    std::unordered_map<uint64_t, float> hover_anim_;
    float live_fps_ = 0.0f;

    // Interactive view state
    uint32_t suggestion_idx_ = SchedulerEngine::random_pick();
    bool suggestion_hidden_ = false;
    bool shutdown_show_sugg_ = false;
    std::string adjust_task_id_;      // Adjust Block is about this delayed block, not the running one
    int park_count_ = 0;              // unfinished Work blocks Park & Close moves
    uint64_t park_count_gen_ = ~0ULL; // the data it was counted from
    bool tune_open_modal_ = false;
    bool strict_help_pinned_ = false;
    bool strict_help_hovered_ = false;
    D2D1_RECT_F strict_help_pop_rect_{};
    D2D1_RECT_F strict_help_rect_{};
    bool modal_submit_attempted_ = false;

    int comp_bucket_ = 0;
    int comp_dur_min_ = 25;
    bool comp_dur_custom_ = false;
    std::wstring in_block_dur_ = L"25";
    Strictness comp_strict_ = Strictness::L2_Focused;
    int comp_rep_kind_ = 0;           // 0 = Once, 1 = Daily, 2 = Weekdays, 3 = Custom
    int comp_rep_unit_ = 1;           // Custom: 0 = days, 1 = weeks, 2 = months
    std::wstring in_rep_every_ = L"1";
    uint8_t comp_rep_days_ = 0;       // Custom weekly: bit 0 = Sunday
    MonthlyBy comp_rep_monthly_ = MonthlyBy::DayOfMonth;
    int comp_rep_end_ = 0;            // 0 = Never, 1 = On date, 2 = After N times
    int64_t comp_until_ = 0;
    std::wstring in_rep_count_ = L"10";
    int64_t comp_date_ = 0;           // Date of a one-off block, first day of a repeating one
    bool comp_date_dated_ = true;     // false: editing a repeating block saved without a first day
    bool comp_date_changed_ = false;
    bool comp_more_open_ = false;
    std::vector<TaskException> comp_exceptions_; // kept on save while their day still belongs to the rule
    struct CompHintKey {
        bool valid = false;
        int st = 0, du = 0;
        RepeatFreq freq = RepeatFreq::None;
        int interval = 0;
        uint8_t weekdays = 0;
        MonthlyBy monthly = MonthlyBy::DayOfMonth;
        RepeatEnd end = RepeatEnd::Never;
        int64_t until_day = 0;
        int count = 0;
        int64_t comp_date = 0;
        std::string editing_id;
        uint64_t data_gen = 0;
        int64_t today = 0;
        bool operator==(const CompHintKey&) const = default;
    } comp_hint_key_{};
    int64_t comp_date_word_day_ = kNoDay;
    int64_t comp_date_word_today_ = kNoDay;
    std::wstring comp_date_word_cache_;
    std::wstring comp_hint_summary_;  // "Every weekday." + next days, or the reason the rule cannot be saved
    std::wstring comp_hint_next_;
    bool comp_hint_rule_error_ = false;
    std::wstring comp_hint_overlap_;
    TriggerType comp_habit_trigger_ = TriggerType::PcUnlock;
    PadConfig comp_pad_{};
    std::wstring in_block_title_;
    std::wstring in_block_time_ = L"19:00";
    std::wstring in_block_tiny_;
    std::wstring in_block_launch_;

    // Tier 4 Guard Appeal modal state
    GuardShieldEvent appeal_event_{};
    std::wstring in_appeal_reason_;
    bool appeal_pending_ = false;
    std::wstring appeal_feedback_;
    bool appeal_feedback_ok_ = false;
    bool appeal_always_ = false; // asked for good, not once
    bool appeal_done_ = false;   // approved, but for less than was asked: the dialog says so before it closes

    // Schedule calendar view state
    int cal_view_ = 1;                  // 0 = Day, 1 = Week, 2 = Month
    int64_t cal_anchor_ = kNoDay;       // a day in the range shown; kNoDay = today
    float cal_scroll_y_ = 0.0f;
    float cal_scroll_target_ = 0.0f;
    float cal_content_h_ = 0.0f;
    float cal_viewport_h_ = 0.0f;
    int cal_scroll_view_ = -1;
    int64_t cal_scroll_first_ = kNoDay; // view + first day: a new range scrolls to its first block
    bool cal_overview_open_ = false;    // the side panel over a narrow calendar
    float cal_panel_scroll_ = 0.0f;
    float cal_panel_content_h_ = 0.0f;
    D2D1_RECT_F cal_panel_rect_{};
    bool cal_panel_overlay_ = false;
    bool cal_has_sel_ = false;
    CalSelection cal_sel_{};
    std::vector<std::vector<CalItem>> cal_items_;
    int64_t cal_items_first_ = 0;
    int cal_items_n_ = 0;
    int64_t cal_items_today_ = 0;
    uint64_t cal_items_gen_ = ~0ull;
    uint64_t data_gen_ = 0;             // bumped by reload_cache
    std::vector<CalEventHit> cal_event_hits_;
    std::vector<std::pair<D2D1_RECT_F, int>> cal_col_hits_; // column rect, day index
    D2D1_RECT_F cal_body_clip_{};
    D2D1_RECT_F cal_scroll_track_{};
    bool dragging_cal_scrollbar_ = false;
    float cal_body_top_ = 0.0f;         // screen y of minute 0
    float cal_hour_h_ = 48.0f;
    int64_t cal_first_ = 0;
    int cal_n_ = 7;
    int cal_minute_ = -1;               // redraw when the clock minute changes
    bool cal_cursor_ns_ = false;
    int cal_hover_hit_ = -1;
    int cal_reveal_min_ = -1;           // scroll this minute into view on the next frame
    float cal_panel_view_h_ = 0.0f;
    CalDrag cal_drag_{};
    CalScope cal_scope_{};
    CalQuickAdd cal_qa_{};
    D2D1_RECT_F cal_qa_rect_{};
    D2D1_RECT_F cal_scope_rect_{};
    MiniMonth mm_{};
    std::wstring in_quick_title_;
    std::wstring in_quick_step_;
    std::wstring cal_range_label_cache_;
    float cal_range_label_w_ = 0.0f;
    int cal_range_view_ = -1;
    int64_t cal_range_anchor_ = kNoDay;
    int64_t cal_range_today_ = kNoDay;
    int cal_planned_totals_[3] = {0, 0, 0};
    int64_t cal_planned_anchor_ = kNoDay;
    int64_t cal_planned_first_ = kNoDay;
    int cal_planned_n_ = 0;
    int cal_planned_view_ = -1;
    uint64_t cal_planned_gen_ = ~0ull;
    std::wstring cal_planned_sum_w_;
    std::wstring cal_planned_w_[3];

    // Cached Today page queries (zero SQLite in render!)
    uint64_t today_cache_gen_ = ~0ull;
    int64_t today_cache_min_ = -1;
    bool today_cache_sess_active_ = false;
    std::string today_cache_bucket_;
    std::wstring today_date_w_;
    struct TodayRow { size_t task; int64_t start_epoch_s; }; // when it runs today, which may not be its usual time
    std::vector<TodayRow> today_rows_;                       // by that time
    uint64_t today_sugg_gen_ = ~0ull;
    bool today_sugg_off_duty_ = false;
    uint32_t today_sugg_idx_ = 0;
    std::optional<ShelfItem> today_sugg_;

    // Plan Today, To Do and prompts
    bool prompts_on_ = true;            // off for QA and benchmark runs
    bool plan_open_ = false;
    bool plan_cover_ = false;           // over the whole screen until answered
    bool plan_was_in_tray_ = false;
    WINDOWPLACEMENT plan_back_{};
    LONG_PTR plan_style_ = 0;
    std::vector<PlanItem> plan_items_;
    std::vector<NextUp> plan_today_;
    std::vector<PlanPick> plan_picks_;  // in the order chosen
    std::vector<int64_t> plan_slots_;   // their start times
    std::string plan_step_id_;          // the chosen thing whose first step is asked for
    std::wstring in_plan_step_;
    std::string plan_time_id_;          // the chosen thing whose time is being typed
    std::wstring in_plan_time_;
    std::string plan_minutes_id_;       // the chosen thing whose length is being typed
    std::wstring in_plan_minutes_;
    std::vector<ReminderEvent> missed_; // more than an hour ago, until answered
    int64_t due_checked_min_ = -1;
    std::wstring in_hours_from_;
    std::wstring in_hours_to_;
    std::wstring plan_msg_;
    uint64_t plan_gen_ = ~0ull;
    int64_t plan_minute_ = 0;
    int plan_later_ = 0;                // times put off today
    std::string plan_later_day_;
    int64_t plan_after_s_ = 0;
    DaysOff days_off_{};
    std::wstring in_capture_;
    std::wstring in_capture_step_;
    std::vector<PlanItem> todo_items_;
    std::optional<NextUp> todo_next_;
    uint64_t todo_gen_ = ~0ull;
    int64_t todo_min_ = -1;
    bool todo_in_block_ = false;
    TimeCheck time_check_;
    bool time_check_due_ = false;
    int64_t break_until_s_ = 0;
    bool ask_next_ = false;             // a block just ended
    int64_t ask_next_at_ = 0;           // when: after a restart it is asked only shortly afterwards
    int pause_minutes_ = 10;
    std::wstring in_pause_note_;
    std::vector<std::function<void()>> prompt_actions_;
    std::string comp_due_day_;          // of the shelf item being edited

    int shelf_id_ = 0;          // the list shown
    int comp_shelf_id_ = 0;     // the list of the item being edited
    int comp_shelf_bucket_ = 2; // of the list being edited
    std::wstring in_shelf_name_;
    std::wstring in_shelf_title_;
    std::vector<std::wstring> in_steps_{1}; // the block or shelf dialog's steps, with an empty one last
    std::wstring in_hero_step_;
    std::string steps_open_; // the task whose steps show below its row on Today
    bool field_bare_ = false; // draw_text_input without a frame of its own
    bool field_on_map_ = false; // draw_text_input straight on the page: a card's colour, as it has no card to be darker than
    std::wstring in_shelf_launch_;
    std::wstring in_shelf_progress_;
    std::string editing_id_; // Empty = creating new item; non-empty = editing existing ID

    int stats_mode_ = 0;  // 0 = Progress, 1 = Activity, 2 = Categories, 3 = Input (Keyboard & Mouse)
    int stats_range_ = 0; // 0 = Today, 1 = 7 Days, 2 = 30 Days, 3 = All
    int stats_tab_ = 0;   // Input sub-tab: 0 = Keyboard, 1 = Mouse
    int hovered_key_idx_ = -1;
    std::wstring in_activity_filter_;
    struct TimelineHit {
        D2D1_RECT_F rect{};
        std::wstring tooltip;
    };
    std::vector<TimelineHit> timeline_hits_;
    int hovered_timeline_idx_ = -1;
    std::vector<D2D1_RECT_F> progress_bar_rects_;
    int hovered_progress_bar_ = -1;
    std::vector<D2D1_RECT_F> consistency_tile_rects_;
    int hovered_consistency_tile_ = -1;

    // Progress Goals modal temporary selections
    int comp_goal_window_ = 20;
    int comp_goal_target_pct_ = 75;
    int comp_goal_baseline_min_ = 15;

    // Manual Activity Category Rule modal state
    std::wstring in_cat_rule_name_;
    std::wstring in_cat_name_;
    int comp_cat_bucket_ = 0; // 0 = Work, 1 = Hobby, 2 = Fun, 3 = Mindless Drift

    // Categories tab: search, filters, and the rows as finished text
    struct CategoryRowText {
        std::wstring name, matches, category, time;
    };
    std::wstring in_category_search_;
    int category_bucket_ = 0; // 0 = All, 1 = Work, 2 = Hobby, 3 = Fun, 4 = Mindless Drift
    bool category_limited_ = false; // only rules with a daily limit
    categories::Sort category_sort_ = categories::Sort::Usage;
    bool category_descending_ = true;
    bool category_loose_open_ = false;
    categories::Usage category_usage_;
    categories::View category_view_;
    std::vector<CategoryRowText> category_rows_;

    // The rule dialog's daily limit
    bool comp_limited_ = false;
    std::wstring in_limit_mins_ = L"15"; // 0 blocks always
    int comp_checkin_min_ = 0;           // check in every N minutes; 0 = off
    bool comp_off_duty_ = false;         // no limit after Park & Close
    bool reveal_limit_ = false;          // a limit was just chosen: scroll its fields into view
    // Match rules of the open dialog: match and except per kind; a kind shows once added
    std::array<std::wstring, 8> in_rules_{};
    std::vector<std::array<std::wstring, 4>> in_rule_sets_; // combinations: exe, title, URL, package
    uint8_t rule_rows_ = 0;                 // shown kinds: bit 0 exe, 1 title, 2 URL, 3 package
    bool rule_activity_loaded_ = false;
    std::vector<WindowTime> rule_windows_;  // the last 7 days, loaded when the dialog opened
    std::vector<WindowTime> rule_apps_;     // its apps, longest first
    std::string rules_key_;
    MatchPreview rules_preview_{};
    mutable std::string clash_key_;
    mutable RulesProblem clash_problem_{};
    RulesProblem rules_problem_{};
    AppSuggest suggest_{};
    bool reveal_focus_ = false;             // scroll the focused field into view on the next frame
    // The last window that was not Lucent, and the rule it falls under (Categories tab)
    GuardTarget last_target_{};
    std::wstring last_name_w_;
    std::wstring last_rule_w_;

    int exit_tab_ = 0;
    std::wstring in_exit_reason_;

    // Mouse CPI Calibration state
    int cal_ref_idx_ = 0;
    std::wstring in_mouse_cpi_ = L"800";
    double cal_measured_cpi_ = 0.0;

    TextFieldId focused_field_ = TextFieldId::None;
    // The focused field's cursor and selection
    text_edit::State edit_{};
    TextFieldId edit_field_ = TextFieldId::None; // the field edit_ belongs to
    float edit_scroll_x_ = 0.0f;                 // a one-line field scrolls to keep its cursor in view
    uint64_t caret_ms_ = 0;                      // when the cursor last moved; it blinks from there
    bool dragging_text_ = false;
    uint64_t last_click_ms_ = 0;
    int click_run_ = 0;
    float last_click_x_ = 0.0f, last_click_y_ = 0.0f;
    // Text of each field as it was last drawn, for the cursor, the mouse and the wrapped height
    std::unordered_map<int, FieldLayout> field_layouts_;
    bool clipping_hits_ = false;
    bool modal_clipping_hits_ = false;
    bool tracking_mouse_ = false;
    uint64_t pressed_btn_hash_ = 0;
    // Keyboard focus on a dialog footer button (0 = none); shown as a ring, cleared by the mouse.
    uint64_t focused_btn_hash_ = 0;
    std::vector<uint64_t> footer_btn_hashes_; // enabled footer buttons of the open dialog, last frame
    bool dragging_scrollbar_ = false;
    bool dragging_modal_scrollbar_ = false;
    D2D1_RECT_F scrollbar_track_{};
    D2D1_RECT_F modal_scrollbar_track_{};
    D2D1_RECT_F modal_body_clip_{};
    D2D1_RECT_F modal_rect_{}; // the open dialog's frame, last frame (the toast keeps clear of it)
    float scrollbar_drag_offset_ = 0.0f;
    std::vector<HitButton> buttons_;
    std::vector<HitSlider> sliders_;
    std::vector<HitField> fields_;
    std::vector<D2D1_RECT_F> key_rects_; // one per key, then the right Shift
    D2D1_RECT_F content_clip_{};
    float mouse_x_ = -1.0f;
    float mouse_y_ = -1.0f;
    SliderId dragging_slider_ = SliderId::None;
    HitSlider dragging_slider_meta_{};

    std::wstring toast_msg_;
    uint64_t toast_until_ms_ = 0;
    bool toast_has_undo_ = false;
    bool toast_finish_ = false;               // it offers to undo the end of a block, as the card after it does
    std::vector<std::string> after_finish_;   // the habits that end set off
    std::function<void()> undo_restore_; // restores the last deleted item; empty = nothing to undo
    int64_t utility_unlock_until_epoch_ = 0;

    int motif_anim_step_ = -1;
    uint64_t motif_play_start_ms_ = 0;
    PadConfig motif_playing_cfg_{};
};

} // namespace lucent::win
