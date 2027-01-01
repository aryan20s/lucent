#include "app_window_internal.hpp"
#include "lucent/text_util.hpp"
#include "gemini_winhttp.hpp"
#include "lucent/gemini_client.hpp"

#include <dwmapi.h>
#include <windowsx.h>
#include <wtsapi32.h>

#include <cstring>
#include <sstream>
#include <thread>

namespace lucent::win {

using namespace lucent::ui::theme;
using namespace lucent::win::detail;
using Microsoft::WRL::ComPtr;
uint64_t AppWindow::hash_id(const char* s, size_t len) noexcept {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint8_t>(s[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

namespace {

constexpr const wchar_t* kMainWindowClass = L"LucentV2MainWindow";
constexpr LRESULT kActivateAccepted = 0x4C55;
constexpr int64_t kQuitHourSec = 3600;

UINT activate_message() {
    static const UINT msg = RegisterWindowMessageW(L"Lucent.ActivateRunningInstance");
    return msg;
}

} // namespace

bool AppWindow::activate_running_instance() {
    const UINT msg = activate_message();
    if (msg == 0) return false;
    for (HWND h = nullptr; (h = FindWindowExW(nullptr, h, kMainWindowClass, nullptr)) != nullptr;) {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        AllowSetForegroundWindow(pid);
        DWORD_PTR reply = 0;
        if (SendMessageTimeoutW(h, msg, 0, 0, SMTO_ABORTIFHUNG, 1000, &reply) != 0 &&
            reply == static_cast<DWORD_PTR>(kActivateAccepted)) {
            return true;
        }
    }
    return false;
}

AppWindow::AppWindow(bool use_memory_db) : memory_db_(use_memory_db), sched_(db_) {
    using P = std::chrono::steady_clock::period;
    qpc_freq_ = std::max<int64_t>(1, static_cast<int64_t>(P::den / P::num));
    last_qpc_ = qpc_now();

    audio_muter_.on_change([this](const std::vector<std::string>& exes) { db_.save_muted_apps(exes); });
    prompts_on_ = !use_memory_db;
    open_database(use_memory_db ? std::string(":memory:") : PlatformWin::default_db_path());

    comp_pad_ = settings_.default_pad;
    comp_pad_.seed = PadSynth::random_seed();
    buttons_.reserve(64);
    sliders_.reserve(12);
    fields_.reserve(12);
    key_rects_.reserve(SqliteStore::PersistedTelemetry::kKeys + 1);
}

std::wstring AppWindow::database_problem() const {
    return L"The data file could not be opened, so nothing would be saved.\n\n" + to_wide(db_path_) + L"\n" + to_wide(db_.last_error()) +
           L"\n\nClose any program that is using the file, then select Retry.";
}

bool AppWindow::open_database(const std::string& path) {
    db_path_ = path;
    if (!db_.open(path, /*seed_if_empty=*/false)) return false;
    if (db_.add_default_category_rules()) db_.reclassify_activity_events(db_.list_category_rules());
    settings_ = db_.load_settings();
    sched_.set_reset_hour(settings_.daily_reset_hour);
    planner_.set_hours({settings_.task_from_min, settings_.task_to_min});
    load_task_hours();
    const std::string day_b = sched_.day_bucket(now_epoch());
    if (end_off_duty_if_over(settings_, day_b)) db_.save_settings(settings_);
    if (db_.apply_rule_changes(now_epoch()) > 0) db_.reclassify_activity_events(db_.list_category_rules());
    telemetry_ = db_.load_telemetry(day_b);
    guard_cache_.load_from_store(db_);
    refresh_gemini_key_status();
    audio_muter_.restore(db_.list_muted_apps());
    ticked_s_ = now_epoch();
    tick_ms_ = GetTickCount64();
    sched_.restore_session(ticked_s_);
    reload_cache();
    return true;
}

AppWindow::~AppWindow() {
    try {
        ai_->close();
        audio_muter_.unmute_all();
        flush_dirty_state(/*finalize_open_intervals=*/true);
        activity_watcher_.stop();
        win_tel_.stop();
        remove_tray_icon();
        if (tray_icon_) {
            DestroyIcon(tray_icon_);
            tray_icon_ = nullptr;
        }
        if (wts_registered_ && hwnd_) {
            WTSUnRegisterSessionNotification(hwnd_);
            wts_registered_ = false;
        }
        if (power_note_) UnregisterSuspendResumeNotification(std::exchange(power_note_, nullptr));
        guard_overlay_.destroy();
        reminder_win_.destroy();
        sightline_.destroy();
        audio_.stop();
        discard_gpu_resources();
        db_.close();
    } catch (...) {
        // Destructors must never propagate exceptions.
    }
}

void AppWindow::reload_cache() {
    ++data_gen_; // the calendar works out its occurrences again
    // Its items and hit areas index tasks_, so they go with it until the next frame rebuilds them
    cal_items_.clear();
    cal_event_hits_.clear();
    tasks_ = db_.list_tasks();
    habits_ = db_.list_habits();
    shelf_lists_ = db_.list_shelves();
    shelves_ = db_.list_shelf_items();
    if (!shelf_list(shelf_id_)) shelf_id_ = shelf_lists_.empty() ? 0 : shelf_lists_.front().id;
    load_rules();
    exits_ = db_.list_emergency_exits(10);
    days_off_ = db_.days_off(sched_.day_bucket(now_epoch()));
    refresh_service_usage_cache();
    refresh_activity_summary();
    refresh_progress_summary();
    if (page_ == NavPage::Stats && stats_mode_ == 2) refresh_category_usage();
    sync_browser_guard_policy();
    refresh_sightline();
    request_redraw();
}

void AppWindow::refresh_service_usage_cache() {
    service_used_sec_.clear();
    if (!db_.is_open()) return;
    const std::string day_b = sched_.day_bucket(now_epoch());
    for (const auto& r : category_rules_) {
        if (r.has_limit()) service_used_sec_[r.id] = db_.compute_used_seconds(r.id, day_b);
    }
}

void AppWindow::refresh_activity_summary() {
    if (!db_.is_open()) {
        activity_summary_ = ActivitySummary{};
        return;
    }
    std::vector<std::string> buckets;
    if (stats_range_ != 3) {
        const int days = (stats_range_ == 0) ? 1 : (stats_range_ == 1 ? 7 : 30);
        buckets = SqliteStore::compute_recent_day_buckets(now_epoch(), days, settings_.daily_reset_hour);
    }
    store_current_activity();
    const std::string filter = PlatformWin::to_utf8(in_activity_filter_);
    activity_summary_ = db_.activity_summary(buckets, filter);
    block_records_ = db_.list_block_records(buckets);
    if (const std::string q = text::to_lower_ascii(text::trim_ascii(filter)); !q.empty()) {
        std::erase_if(block_records_, [&](const BlockRecord& r) {
            return text::to_lower_ascii(r.target + "\n" + r.app + "\n" + r.title).find(q) == std::string::npos;
        });
    }
}

void AppWindow::record_block(const std::string& key, BlockRecord rec) {
    // Like the rest of activity, nothing is kept while tracking is off
    const int64_t now_s = now_epoch();
    if (!settings_.activity_tracking_enabled || !block_log_.is_new(key, now_s)) return;
    rec.epoch_s = now_s;
    rec.day_bucket = sched_.day_bucket(now_s);
    if (sched_.guarded().active) rec.context = sched_.guarded().title;
    db_.add_block_record(rec);
    if (!in_tray_ && page_ == NavPage::Stats && stats_mode_ == 1) refresh_activity_summary();
}

// Statistics read stored time only, so the window in use is stored before they are worked out.
void AppWindow::store_current_activity() {
    ActivityEvent* cur = activity_tracker_.is_dirty() ? activity_tracker_.current_event_mut() : nullptr;
    if (cur && db_.upsert_activity_event(*cur)) activity_tracker_.mark_clean();
}

void AppWindow::refresh_progress_summary() {
    if (!db_.is_open()) {
        progress_summary_ = ProgressSummary{};
        return;
    }
    const int64_t now_s = now_epoch();
    const bool is_all = (stats_range_ == 3);
    ProgressOptions opts{};
    opts.range_days = is_all ? 0 : (stats_range_ == 0 ? 1 : (stats_range_ == 1 ? 7 : 30));
    opts.consistency_window_days = settings_.consistency_window_days;
    opts.consistency_target_pct = settings_.consistency_target_pct;
    opts.daily_baseline_minutes = settings_.daily_baseline_minutes;

    const std::vector<std::string> query_buckets = is_all
        ? std::vector<std::string>{}
        : SqliteStore::compute_recent_day_buckets(now_s, 60, settings_.daily_reset_hour);
    const auto sessions = db_.list_session_logs(query_buckets);
    store_current_activity();
    const auto acts = db_.list_hour_totals(query_buckets);
    const auto milestones = db_.list_milestone_events(query_buckets);
    const auto spans = db_.list_limit_totals(query_buckets);
    // The running block counts on the day it began
    int64_t active_elapsed = 0;
    for (const ActiveSession* s : {&std::as_const(sched_).session(), sched_.held()}) {
        if (s && s->active && sched_.day_bucket(s->started_epoch_s) == sched_.day_bucket(now_s)) active_elapsed += s->elapsed_seconds;
    }
    progress_summary_ = ActivityTracker::compute_progress(
        now_s, settings_.daily_reset_hour, opts, sessions, acts, milestones, category_rules_, spans,
        nullptr, active_elapsed);
}

void AppWindow::reclassify_and_refresh() {
    load_rules();
    const int updated = db_.reclassify_activity_events(category_rules_);
    if (auto* cur = activity_tracker_.current_event_mut(); cur && !cur->is_afk) {
        const auto cls = ActivityTracker::classify(cur->app_exe, cur->window_title, cur->domain, cur->url, false, category_rules_);
        cur->category = cls.category;
        cur->bucket = cls.bucket;
    }
    refresh_service_usage_cache();
    refresh_activity_summary();
    refresh_progress_summary();
    refresh_category_usage();
    sync_browser_guard_policy();
    request_redraw();
    if (updated > 0) {
        show_toast(L"Categories updated (" + std::to_wstring(updated) + (updated == 1 ? L" event)" : L" events)"));
    }
}

void AppWindow::persist_settings() {
    db_.save_settings(settings_);
    sync_browser_guard_policy();
    refresh_sightline();
    request_redraw();
}

void AppWindow::persist_telemetry() {
    flush_dirty_state(/*finalize_open_intervals=*/false);
}

void AppWindow::flush_dirty_state(bool finalize_open_intervals) {
    if (!db_.is_open()) return;
    const int64_t now_s = now_epoch();
    sched_.save_session(now_s, /*force=*/sched_.session().active);
    if (!memory_db_) {
        save_waiting();
        const bool writes = finalize_open_intervals || sched_.session().active || telemetry_dirty_ || activity_tracker_.is_dirty() || guard_engine_.is_span_dirty();
        if (writes && ticked_s_ > last_seen_s_) {
            last_seen_s_ = ticked_s_;
            db_.save_app_state("last_seen", std::to_string(last_seen_s_));
        }
    }

    if (finalize_open_intervals) {
        auto fin_act = activity_tracker_.finalize_current(now_s);
        auto fin_sp = guard_engine_.finalize_open_span(now_s);
        ActivityEvent act_copy{};
        ActivityEvent* act_ptr = nullptr;
        if (fin_act.has_value()) {
            act_copy = *fin_act;
            act_ptr = &act_copy;
        }
        const UsageSpan* sp_ptr = fin_sp.has_value() ? &(*fin_sp) : nullptr;
        const SqliteStore::PersistedTelemetry* tel_ptr = telemetry_dirty_ ? &telemetry_ : nullptr;
        if (tel_ptr || act_ptr || sp_ptr) {
            db_.flush_periodic_batch(tel_ptr, act_ptr, sp_ptr);
            telemetry_dirty_ = false;
            if (sp_ptr) refresh_service_usage_cache();
        }
        return;
    }

    const SqliteStore::PersistedTelemetry* tel_ptr = telemetry_dirty_ ? &telemetry_ : nullptr;
    ActivityEvent* act_ptr = activity_tracker_.is_dirty() ? activity_tracker_.current_event_mut() : nullptr;
    const UsageSpan* sp_ptr = guard_engine_.is_span_dirty() ? guard_engine_.open_span() : nullptr;

    if (!tel_ptr && !act_ptr && !sp_ptr) return;

    if (db_.flush_periodic_batch(tel_ptr, act_ptr, sp_ptr)) {
        telemetry_dirty_ = false;
        if (act_ptr) activity_tracker_.mark_clean();
        if (sp_ptr) {
            guard_engine_.mark_span_clean();
            refresh_service_usage_cache();
        }
    }
}

void AppWindow::save_window_geometry() {
    if (!hwnd_ || qa_mode_ || in_tray_ || plan_cover_ || !db_.is_open()) return;
    WINDOWPLACEMENT wp{};
    wp.length = sizeof(wp);
    if (!GetWindowPlacement(hwnd_, &wp)) return;
    const RECT& r = wp.rcNormalPosition;
    const int w = r.right - r.left;
    const int h = r.bottom - r.top;
    if (w >= 720 && h >= 520) {
        settings_.win_x = r.left;
        settings_.win_y = r.top;
        settings_.win_w = w;
        settings_.win_h = h;
        settings_.win_maximized = (wp.showCmd == SW_SHOWMAXIMIZED);
        db_.save_settings(settings_);
    }
}

void AppWindow::update_window_title() {
    if (!hwnd_) return;
    const wchar_t* prefix = L"Today";
    switch (page_) {
    case NavPage::Today:    prefix = L"Today"; break;
    case NavPage::Schedule: prefix = L"Schedule"; break;
    case NavPage::Shelves:  prefix = L"Shelves"; break;
    case NavPage::Stats:    prefix = L"Statistics"; break;
    case NavPage::Settings: prefix = L"Settings"; break;
    }
    const std::wstring title = std::wstring(prefix) + L" — Lucent";
    SetWindowTextW(hwnd_, title.c_str());
}

bool AppWindow::animations_enabled() const noexcept {
    BOOL enabled = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) {
        return enabled != FALSE;
    }
    return true;
}

void AppWindow::refresh_sightline() {
    const SightlineStatus st = sched_.compute_sightline_status(now_epoch(), /*off_duty=*/false, 300);
    const bool want = settings_.sightline_enabled && !qa_mode_ && st.should_show;
    if (want) {
        sightline_.update_content(to_wide(st.title), to_wide(st.timing), st.is_active, st.is_running);
    }
    sightline_.set_visible(want);
    // Never raised over a block card or the full-screen plan; the next tick after they close does it
    if (want && !plan_cover_ && !guard_overlay_.is_visible()) sightline_.keep_on_top();
}

const wchar_t* AppWindow::strict_word(Strictness s) noexcept {
    switch (s) {
    case Strictness::L1_Gentle:   return L"Gentle";
    case Strictness::L2_Focused:  return L"Focused";
    case Strictness::L3_Lockdown: return L"Lockdown";
    case Strictness::Rest:        return L"Rest";
    }
    return L"Focused";
}

std::wstring AppWindow::to_wide(const std::string& utf8) { return PlatformWin::to_wide(utf8); }

std::wstring AppWindow::format_mmss(int secs) {
    const int s = std::max(0, secs);
    wchar_t buf[16]{};
    std::swprintf(buf, 16, L"%02d:%02d", s / 60, s % 60);
    return std::wstring(buf);
}

std::wstring AppWindow::format_meters(double m) {
    return (m >= 1000.0) ? std::format(L"{:.2f} km", m / 1000.0)
                         : std::format(L"{:.1f} m", m);
}

std::wstring AppWindow::format_count(uint64_t n) {
    wchar_t buf[32]{};
    if (n >= 1000000ULL) std::swprintf(buf, 32, L"%.2f M", static_cast<double>(n) / 1000000.0);
    else if (n >= 1000ULL) std::swprintf(buf, 32, L"%.1f k", static_cast<double>(n) / 1000.0);
    else std::swprintf(buf, 32, L"%llu", static_cast<unsigned long long>(n));
    return std::wstring(buf);
}

// ============================================================================
// SYSTEM TRAY (Procedural Sapphire Orb Icon + Close-to-Tray Zero Rendering)
// ============================================================================

HICON AppWindow::create_lucent_icon() {
    constexpr int S = 32;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = S;
    bi.bV5Height = -S;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP color_bmp = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    HBITMAP mask_bmp = CreateBitmap(S, S, 1, 1, nullptr);
    ReleaseDC(nullptr, hdc);

    if (color_bmp && bits) {
        auto* px = static_cast<uint32_t*>(bits);
        for (int y = 0; y < S; ++y) {
            for (int x = 0; x < S; ++x) {
                const float dx = (static_cast<float>(x) + 0.5f - 16.0f) / 13.5f;
                const float dy = (static_cast<float>(y) + 0.5f - 16.0f) / 13.5f;
                const float r = std::hypot(dx, dy);
                if (r <= 1.0f) {
                    const float a = std::clamp((1.0f - r) * 6.0f, 0.0f, 1.0f);
                    const float spec = std::exp(-((dx + 0.32f) * (dx + 0.32f) + (dy + 0.35f) * (dy + 0.35f)) * 4.5f);
                    const uint32_t rr = static_cast<uint32_t>(std::clamp(44.0f + spec * 210.0f, 0.0f, 255.0f));
                    const uint32_t gg = static_cast<uint32_t>(std::clamp(168.0f + spec * 87.0f, 0.0f, 255.0f));
                    const uint32_t bb = static_cast<uint32_t>(std::clamp(245.0f + spec * 10.0f, 0.0f, 255.0f));
                    const uint32_t aa = static_cast<uint32_t>(a * 255.0f);
                    px[y * S + x] = (aa << 24) | (rr << 16) | (gg << 8) | bb;
                } else {
                    px[y * S + x] = 0;
                }
            }
        }
    }

    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmMask = mask_bmp;
    ii.hbmColor = color_bmp;
    HICON icon = CreateIconIndirect(&ii);
    if (color_bmp) DeleteObject(color_bmp);
    if (mask_bmp) DeleteObject(mask_bmp);
    return icon;
}

void AppWindow::init_tray_icon() {
    if (tray_added_ || qa_mode_ || !hwnd_) return;
    if (!tray_icon_) tray_icon_ = create_lucent_icon();
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = kMsgTrayIcon;
    nid.hIcon = tray_icon_ ? tray_icon_ : LoadIconW(nullptr, IDI_APPLICATION);
    wcsncpy_s(nid.szTip, std::size(nid.szTip), L"Lucent", _TRUNCATE);
    tray_added_ = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
}

void AppWindow::remove_tray_icon() {
    if (!tray_added_ || !hwnd_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    tray_added_ = false;
}

void AppWindow::hide_to_tray() {
    if (in_tray_ || plan_cover_) return; // Plan Today is answered first
    close_plan();
    init_tray_icon();
    save_window_geometry();
    in_tray_ = true;
    animating_ = false;
    dirty_ = false;
    persist_telemetry();
    ShowWindow(hwnd_, SW_HIDE);
    // Release GPU swapchain & backdrop bitmap completely so background GPU usage is 0.0%!
    discard_gpu_resources();
}

void AppWindow::restore_from_tray() {
    in_tray_ = false;
    if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
    ShowWindow(hwnd_, std::exchange(maximize_on_show_, false) ? SW_SHOWMAXIMIZED : SW_SHOW);
    SetForegroundWindow(hwnd_);
    last_qpc_ = qpc_now();
    request_redraw();
}

void AppWindow::show_tray_menu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, kCmdTrayOpen, L"Open Lucent");
    const ActiveSession& s = sched_.session();
    const PauseState pause = pause_state(s);
    const std::wstring quick = !s.active ? L"Plan Today…" : !s.running && !session_is_locked(s) ? L"Resume Active Block"
                             : session_is_locked(s) ? L"Pause Active Block" : to_wide(pause_label(pause));
    AppendMenuW(menu, MF_STRING | (session_is_locked(s) || (s.active && s.running && !pause.can) ? MF_GRAYED : 0), kCmdTrayQuick, quick.c_str());
    AppendMenuW(menu, MF_STRING | (settings_.sightline_enabled ? MF_CHECKED : 0), kCmdTraySight, L"Show Corner Sightline");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdTrayRestart, new_version_.ready() ? L"Restart to Update" : L"Restart Lucent");
    AppendMenuW(menu, MF_STRING, kCmdTrayQuit, L"Quit Lucent");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    const UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);

    if (cmd == kCmdTrayOpen) {
        restore_from_tray();
    } else if (cmd == kCmdTrayQuick) {
        if (!sched_.session().active) open_plan(/*cover=*/false);
        else if (sched_.session().running) pause_for(session_is_gentle(sched_.session()) ? 0 : 10); // no dialog from the tray: a strict block asks again in 10 min
        else toggle_pause();
        refresh_sightline();
        if (!in_tray_) request_redraw();
    } else if (cmd == kCmdTraySight) {
        settings_.sightline_enabled = !settings_.sightline_enabled;
        persist_settings();
    } else if (cmd == kCmdTrayRestart) {
        restart();
    } else if (cmd == kCmdTrayQuit) {
        request_quit();
    }
}

void AppWindow::after_block(bool held, std::function<void()> then) {
    if (!held) {
        then();
        return;
    }
    restore_from_tray();
    open_modal(ModalKind::EmergencyExit);
    exit_tab_ = 1;
    focused_field_ = TextFieldId::ExitReason;
    after_exit_ = std::move(then);
}

void AppWindow::when_unlocked(std::function<void()> then) {
    after_block(session_is_locked(sched_.guarded()), std::move(then));
}

void AppWindow::start_session(std::function<bool()> start, const std::string& launch, bool show_today) {
    after_block(session_is_strict(sched_.guarded()), [this, start = std::move(start), launch, show_today]() {
        if (!start()) return;
        if (!launch.empty() && !qa_mode_) PlatformWin::launch_target(launch);
        reload_cache();
        if (show_today) switch_page(NavPage::Today);
    });
}

void AppWindow::start_task_session(const std::string& task_id, bool tiny, const std::string& launch, bool show_today) {
    if (sched_.is_session_task(task_id)) return;
    start_session([this, task_id, tiny]() {
        return sched_.start_task(task_id, tiny, now_epoch());
    }, launch, show_today);
}

void AppWindow::toggle_pause() {
    if (sched_.session().running) {
        open_pause();
        return;
    }
    sched_.resume();
    refresh_sightline();
    request_redraw();
}

void AppWindow::request_quit() {
    after_block(session_is_strict(sched_.guarded()), [this]() {
        if (!settings_.reopen_when_closed) {
            quit_now();
            return;
        }
        close_plan();
        restore_from_tray();
        open_modal(ModalKind::QuitLucent);
    });
}

void AppWindow::quit_now() {
    quitting_ = true;
    PostMessageW(hwnd_, WM_CLOSE, 0, 0);
}

// Free at any time, in Lockdown too: the block goes on in the Lucent that opens, so nothing is got out of.
void AppWindow::restart() {
    quitting_ = true; // or the new one would find this one and only show it
    flush_dirty_state(/*finalize_open_intervals=*/false);
    if (!reopen::start_again(in_tray_)) {
        quitting_ = false;
        show_toast(L"Lucent could not start again, so it stays open");
        return;
    }
    PostMessageW(hwnd_, WM_CLOSE, 0, 0);
}

int64_t AppWindow::next_reset_s() const {
    return local_epoch_at(logical_today(now_epoch()) + 1, settings_.daily_reset_hour * 60);
}

void AppWindow::quit_for(bool until_tomorrow) {
    if (session_is_strict(sched_.guarded())) { // started from a card while the dialog was open
        request_quit();
        return;
    }
    const std::string today = sched_.day_bucket(now_epoch());
    const bool allowed = until_tomorrow ? days_off_.today || days_off_.left > 0 : hour_quits_left(settings_, today, hour_quits_per_day()) > 0;
    if (!allowed) return;
    if (!reopen::wait_until(until_tomorrow ? next_reset_s() : now_epoch() + kQuitHourSec)) {
        show_toast(L"Lucent could not arrange to reopen, so it stays open");
        return;
    }
    quit_now();
    if (!until_tomorrow) {
        count_hour_quit(settings_, today);
        persist_settings();
    } else if (!days_off_.today) {
        take_day_off();
    }
}

void AppWindow::keep_open(int quick_restarts) {
    if (settings_.reopen_when_closed) watcher_.start(quick_restarts);
}

// ============================================================================
// WINDOW CREATION, HIGH-FPS ADAPTIVE LOOP & GPU BENCHMARK
// ============================================================================

bool AppWindow::create(HINSTANCE hInstance, int nCmdShow) {
    hinst_ = hInstance;
    if (!create_d2d_resources()) return false;

    tray_icon_ = create_lucent_icon();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &AppWindow::wnd_proc;
    wc.hInstance = hInstance;
    wc.hIcon = tray_icon_;
    wc.hIconSm = tray_icon_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kMainWindowClass;
    RegisterClassExW(&wc);

    // Restore remembered window size and position (KDE HIG: Remember history)
    int init_w = std::clamp(settings_.win_w, 720, 3840);
    int init_h = std::clamp(settings_.win_h, 520, 2160);
    int sx = (GetSystemMetrics(SM_CXSCREEN) - init_w) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - init_h) / 2;
    if (settings_.win_x >= -32000 && settings_.win_y >= -32000 &&
        (settings_.win_x != -1 || settings_.win_y != -1)) {
        RECT cand{settings_.win_x, settings_.win_y, settings_.win_x + init_w, settings_.win_y + init_h};
        HMONITOR mon = MonitorFromRect(&cand, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (mon && GetMonitorInfoW(mon, &mi)) {
            init_w = std::min(init_w, static_cast<int>(mi.rcWork.right - mi.rcWork.left));
            init_h = std::min(init_h, static_cast<int>(mi.rcWork.bottom - mi.rcWork.top));
            sx = std::clamp(settings_.win_x, static_cast<int>(mi.rcWork.left),
                            static_cast<int>(mi.rcWork.right) - init_w);
            sy = std::clamp(settings_.win_y, static_cast<int>(mi.rcWork.top),
                            static_cast<int>(mi.rcWork.bottom) - init_h);
        }
    }

    hwnd_ = CreateWindowExW(
        0, wc.lpszClassName, L"Today — Lucent", WS_OVERLAPPEDWINDOW,
        sx, sy, init_w, init_h,
        nullptr, nullptr, hInstance, this);
    if (!hwnd_) return false;

    dpi_ = static_cast<float>(GetDpiForWindow(hwnd_));
    if (dpi_ < 72.0f) dpi_ = 96.0f;

    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, 20, &dark, sizeof(dark));
    COLORREF cap = RGB(8, 13, 24);
    DwmSetWindowAttribute(hwnd_, 35, &cap, sizeof(cap));

    wts_registered_ = WTSRegisterSessionNotification(hwnd_, NOTIFY_FOR_THIS_SESSION) != FALSE;
    // Computers with Modern Standby tell of sleep only when asked to
    power_note_ = RegisterSuspendResumeNotification(hwnd_, DEVICE_NOTIFY_WINDOW_HANDLE);
    if (!qa_mode_ && !memory_db_) starts_with_windows_ = startup::enabled();

    // Start zero-hook, zero-cursor-lag Raw Input telemetry with calibrated physical CPI!
    win_tel_.set_mouse_cpi(settings_.mouse_cpi);
    if (settings_.input_stats_enabled) {
        win_tel_.start(hInstance);
    }
    if (!qa_mode_) audio_muter_.unmute_all(); // left muted by a copy that was killed
    if (settings_.activity_tracking_enabled && !qa_mode_) {
        activity_watcher_.start(hwnd_, kMsgActivityChg, kMsgBrowserAct, /*start_browser_listener=*/true);
    }
    sync_browser_guard_policy();
    live_snap_ = activity_watcher_.capture_snapshot(now_epoch(), settings_.afk_threshold_sec);
    live_fg_.exe_name = live_snap_.app_exe;
    live_fg_.window_title = live_snap_.window_title;

    sightline_.create(hInstance, d2d_factory_.Get(), dwrite_.Get(), [this]() { restore_from_tray(); });
    refresh_sightline();

    reminder_win_.create(hInstance, d2d_factory_.Get(), dwrite_.Get(), &audio_,
                         [this](const ReminderEvent& ev, ReminderAction act) {
                             handle_reminder_action(ev, act);
                         });
    reminder_win_.on_prompt([this](const std::string&, int button) { on_prompt(button); });

    guard_overlay_.create(hInstance, d2d_factory_.Get(), dwrite_.Get(),
                          [this](const GuardShieldEvent& ev, GuardShieldAction act) {
                              handle_guard_shield_action(ev, act);
                          });

    if (settings_.close_to_tray) {
        init_tray_icon();
    }
    SetTimer(hwnd_, kTimerSecId, 1000, nullptr);

    const int show_cmd = (nCmdShow == SW_SHOWNORMAL && settings_.win_maximized && !qa_mode_) ? SW_SHOWMAXIMIZED : nCmdShow;
    if (nCmdShow == SW_HIDE) { // brought back: stays in the tray until it is opened or has something to ask
        in_tray_ = true;
        maximize_on_show_ = settings_.win_maximized;
        init_tray_icon();
    } else {
        ShowWindow(hwnd_, show_cmd);
        UpdateWindow(hwnd_);
    }
    update_window_title();
    request_redraw();

    // What was still waiting to be answered, and what came due since Lucent last ran
    if (!qa_mode_ && !memory_db_) {
        load_waiting();
        take_missed(sched_.collect_missed_reminders(now_epoch(), last_seen_s_));
    }
    return true;
}

int AppWindow::run() {
    MSG msg{};
    for (;;) {
        // When hidden in tray OR completely settled/idle, block cleanly at 0.0% CPU & 0.0% GPU!
        const bool need_active_loop = !in_tray_ && (dirty_ || animating_ || focused_field_ != TextFieldId::None || motif_anim_step_ >= 0 || win_tel_.is_calibrating());

        if (!need_active_loop) {
            const BOOL r = GetMessageW(&msg, nullptr, 0, 0);
            if (r <= 0) break;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            last_qpc_ = qpc_now();
            continue;
        }

        // Drain ALL queued input events first so high-polling-rate mice never lag!
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return static_cast<int>(msg.wParam);
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        if (in_tray_) continue;

        const int64_t now = qpc_now();
        const float dt = std::clamp(static_cast<float>(now - last_qpc_) / static_cast<float>(qpc_freq_), 0.0002f, 0.05f);
        last_qpc_ = now;

        const bool still_anim = step_animations(dt);
        animating_ = still_anim;

        // Blink cursor at 2Hz without burning frames when idle
        if (focused_field_ != TextFieldId::None) {
            const uint64_t phase = (GetTickCount64() - caret_ms_) / 500ULL;
            if (phase != last_blink_phase_) {
                last_blink_phase_ = phase;
                dirty_ = true;
            }
        }

        if (dirty_ || animating_ || win_tel_.is_calibrating()) {
            dirty_ = false;
            render(/*uncapped_present=*/true);
            const int64_t after = qpc_now();
            const float frame_s = std::max(0.0001f, static_cast<float>(after - now) / static_cast<float>(qpc_freq_));
            live_fps_ = (live_fps_ <= 0.1f) ? (1.0f / frame_s) : (live_fps_ * 0.9f + (1.0f / frame_s) * 0.1f);
        } else {
            // Only cursor blink is pending -> wait cleanly instead of spinning
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 120, QS_ALLINPUT);
        }
    }
    return static_cast<int>(msg.wParam);
}


void AppWindow::switch_page(NavPage p) {
    if (page_ == p) return;
    cal_close_popovers();
    cal_drag_ = CalDrag{};
    mm_.open = false;
    page_ = p;
    page_anim_ = animations_enabled() ? 0.0f : 1.0f;
    if (!animations_enabled()) nav_pill_y_ = ui::theme::kNavTop + static_cast<int>(page_) * ui::theme::kNavStep;
    scroll_y_ = 0.0f;
    scroll_target_ = 0.0f;
    focused_field_ = TextFieldId::None;
    caret_to_end();
    animating_ = animations_enabled();
    if (page_ == NavPage::Stats) {
        if (stats_mode_ == 0) refresh_progress_summary();
        else if (stats_mode_ == 1) refresh_activity_summary();
        else if (stats_mode_ == 2) refresh_category_usage();
    }
    update_window_title();
    request_redraw();
}

void AppWindow::open_modal(ModalKind m, bool keep_edit_state) {
    if (!keep_edit_state) {
        editing_id_.clear();
        if (m == ModalKind::NewBlock || m == ModalKind::NewHabit) {
            in_block_title_.clear();
            in_block_desc_.clear();
            in_block_time_ = L"19:00";
            in_block_tiny_.clear();
            load_steps({}, {});
            in_block_launch_.clear();
            set_rule_fields({});
            comp_bucket_ = 0;
            set_composer_duration(25);
            comp_strict_ = Strictness::L2_Focused;
            // A new block is dated: the day in view, else today
            comp_date_ = default_new_block_day();
            comp_date_dated_ = true;
            comp_date_changed_ = false;
            comp_rep_kind_ = 0;
            comp_rep_unit_ = 1;
            in_rep_every_ = L"1";
            comp_rep_days_ = static_cast<uint8_t>(1u << weekday_of(comp_date_));
            comp_rep_monthly_ = MonthlyBy::DayOfMonth;
            comp_rep_end_ = 0;
            comp_until_ = comp_date_ + 28;
            in_rep_count_ = L"10";
            comp_more_open_ = false;
            comp_exceptions_.clear();
            comp_habit_trigger_ = TriggerType::PcUnlock;
            comp_pad_ = settings_.default_pad;
            comp_pad_.seed = PadSynth::random_seed();
        } else if (m == ModalKind::NewShelfItem) {
            comp_shelf_id_ = shelf_id_;
            in_shelf_title_.clear();
            load_steps({}, {});
            in_shelf_launch_.clear();
            in_shelf_progress_ = (shelf_id_ == kWatchShelf) ? L"Ep 1" : L"";
            set_composer_duration(25);
            comp_due_day_.clear();
        } else if (m == ModalKind::EditShelf) {
            in_shelf_name_.clear();
            comp_shelf_bucket_ = 2;
        } else if (m == ModalKind::EditCategoryRule) {
            set_rule_fields({});
            in_cat_rule_name_.clear();
            in_cat_name_ = L"Work";
            comp_cat_bucket_ = 0;
            comp_limited_ = false;
            in_limit_mins_ = L"15";
            comp_checkin_min_ = 0;
        comp_off_duty_ = false;
        } else if (m == ModalKind::CountIdle) {
            set_rule_fields(count_idle_.edited());
        } else if (m == ModalKind::Terminals) {
            show_terminal_lists(terminals_.edited());
        } else if (m == ModalKind::ProgressGoals) {
            comp_goal_window_ = settings_.consistency_window_days;
            comp_goal_target_pct_ = settings_.consistency_target_pct;
            comp_goal_baseline_min_ = settings_.daily_baseline_minutes;
        }
    }
    if (plan_open_) close_plan();
    // Popovers belong to what was in front before the dialog
    cal_qa_.open = false;
    cal_scope_ = CalScope{};
    cal_drag_ = CalDrag{};
    mm_.open = false;
    comp_hint_key_.valid = false;
    after_exit_ = nullptr;
    adjust_task_id_.clear();
    modal_ = m;
    modal_anim_ = animations_enabled() ? 0.0f : 1.0f;
    tune_open_modal_ = false;
    tune_modal_anim_ = 0.0f;
    modal_scroll_y_ = 0.0f;
    modal_scroll_target_ = 0.0f;
    modal_content_h_ = 0.0f;
    modal_viewport_h_ = 0.0f;
    strict_help_pinned_ = false;
    strict_help_hovered_ = false;
    modal_submit_attempted_ = false;
    dragging_modal_scrollbar_ = false;
    caret_to_end();
    reveal_focus_ = false;
    suggest_ = AppSuggest{};
    rules_key_.clear();
    rules_preview_ = MatchPreview{};
    rules_problem_ = RulesProblem{};
    // The preview and the suggested apps come from activity read once here (a block's, with More options)
    rule_activity_loaded_ = false;
    rule_windows_.clear();
    rule_apps_.clear();
    if (m == ModalKind::EditCategoryRule || m == ModalKind::CountIdle || m == ModalKind::Terminals || (m == ModalKind::NewBlock && comp_more_open_)) load_rule_activity();
    focused_btn_hash_ = 0;
    footer_btn_hashes_.clear();
    if (m == ModalKind::NewBlock || m == ModalKind::NewHabit) focused_field_ = TextFieldId::BlockTitle;
    else if (m == ModalKind::NewShelfItem) focused_field_ = TextFieldId::ShelfTitle;
    else if (m == ModalKind::EditShelf) focused_field_ = TextFieldId::ShelfName;
    else if (m == ModalKind::EditCategoryRule) focused_field_ = TextFieldId::CatRuleName;
    else if (m == ModalKind::EmergencyExit) { exit_tab_ = 0; in_exit_reason_.clear(); focused_field_ = TextFieldId::None; }
    else if (m == ModalKind::GuardAppeal) { focused_field_ = TextFieldId::AppealReason; }
    else if (m == ModalKind::CalibrateMouse) {
        win_tel_.stop_calibration();
        cal_measured_cpi_ = 0.0;
        in_mouse_cpi_ = std::to_wstring(static_cast<int>(std::round(settings_.mouse_cpi)));
        focused_field_ = TextFieldId::None;
    }
    else focused_field_ = TextFieldId::None;
    animating_ = animations_enabled();
    request_redraw();
}

void AppWindow::open_edit_task(const TaskBlock& t) {
    editing_id_ = t.id;
    in_block_title_ = to_wide(t.title);
    in_block_desc_ = to_wide(t.description);
    in_block_time_ = to_wide(t.start_time.empty() ? "19:00" : t.start_time);
    load_steps(t.tiny_action, t.steps);
    in_block_launch_ = to_wide(t.launch_target);
    set_rule_fields(t.allowed);
    comp_bucket_ = std::clamp(static_cast<int>(t.bucket), 0, 2);
    set_composer_duration(t.duration_minutes);
    comp_strict_ = (t.strictness == Strictness::Rest) ? Strictness::L1_Gentle : t.strictness;

    // When: the first day (today for a repeating block saved without one), the rule and its end
    const int64_t today = local_day_of(now_epoch());
    const int64_t first = task_first_day(t);
    comp_date_dated_ = (first != kNoDay);
    comp_date_ = comp_date_dated_ ? first : today;
    comp_date_changed_ = false;
    const RepeatRule& r = t.repeat;
    comp_rep_unit_ = 1;
    in_rep_every_ = std::to_wstring(std::max(1, r.interval));
    comp_rep_days_ = (r.freq == RepeatFreq::Weekly && (r.weekdays & 0x7Fu)) ? static_cast<uint8_t>(r.weekdays & 0x7Fu)
                                                                           : static_cast<uint8_t>(1u << weekday_of(comp_date_));
    comp_rep_monthly_ = r.monthly;
    const bool every_day = r.interval == 1 && (r.freq == RepeatFreq::Daily || (r.freq == RepeatFreq::Weekly && (r.weekdays & 0x7Fu) == 0x7Fu));
    if (r.freq == RepeatFreq::None) comp_rep_kind_ = 0;
    else if (every_day) comp_rep_kind_ = 1;
    else if (r.freq == RepeatFreq::Weekly && r.interval == 1 && (r.weekdays & 0x7Fu) == 0x3Eu) comp_rep_kind_ = 2;
    else {
        comp_rep_kind_ = 3;
        comp_rep_unit_ = (r.freq == RepeatFreq::Daily) ? 0 : (r.freq == RepeatFreq::Weekly ? 1 : 2);
    }
    comp_rep_end_ = (r.end == RepeatEnd::Until) ? 1 : (r.end == RepeatEnd::Count ? 2 : 0);
    int64_t until = 0;
    comp_until_ = parse_day_key(r.until, until) ? until : comp_date_ + 28;
    in_rep_count_ = std::to_wstring(r.count > 0 ? r.count : 10);
    comp_exceptions_ = t.exceptions;

    comp_pad_ = PadSynth::sanitized(t.pad);
    // More options opens by itself when the block already uses one of them
    comp_more_open_ = !t.launch_target.empty() || rule_match::has_rules(t.allowed) || pad_tuned(comp_pad_);
    open_modal(ModalKind::NewBlock, /*keep_edit_state=*/true);
}

void AppWindow::open_edit_habit(const HabitTrigger& h) {
    editing_id_ = h.id;
    in_block_title_ = to_wide(h.title);
    in_block_time_ = to_wide(h.trigger_type == TriggerType::Clock ? h.trigger_spec : "19:00");
    in_block_tiny_ = to_wide(first_step(h.tiny_action));
    in_block_launch_ = to_wide(h.launch_target);
    comp_bucket_ = std::clamp(static_cast<int>(h.bucket), 0, 2);
    comp_habit_trigger_ = h.trigger_type;
    comp_pad_ = PadSynth::sanitized(h.pad);
    open_modal(ModalKind::NewHabit, /*keep_edit_state=*/true);
}

void AppWindow::open_edit_shelf(const ShelfItem& s) {
    editing_id_ = s.id;
    comp_shelf_id_ = s.shelf;
    in_shelf_title_ = to_wide(s.title);
    load_steps(s.tiny_action, s.steps);
    comp_due_day_ = s.due_day;
    in_shelf_launch_ = to_wide(s.launch_target);
    in_shelf_progress_ = to_wide(s.progress_cursor);
    set_composer_duration(s.est_minutes);
    open_modal(ModalKind::NewShelfItem, /*keep_edit_state=*/true);
}

const Shelf* AppWindow::shelf_list(int id) const {
    const auto it = std::find_if(shelf_lists_.begin(), shelf_lists_.end(), [&](const Shelf& s) { return s.id == id; });
    return it == shelf_lists_.end() ? nullptr : &*it;
}

int AppWindow::editing_shelf_list() const {
    return editing_id_.empty() ? -1 : std::stoi(editing_id_);
}

void AppWindow::open_edit_shelf_list(const Shelf& s) {
    editing_id_ = std::to_string(s.id);
    in_shelf_name_ = to_wide(s.name);
    comp_shelf_bucket_ = std::clamp(static_cast<int>(s.bucket), 0, 2);
    open_modal(ModalKind::EditShelf, /*keep_edit_state=*/true);
}

void AppWindow::delete_shelf_list(const Shelf& shelf) {
    std::vector<ShelfItem> items;
    for (const auto& i : shelves_) if (i.shelf == shelf.id) items.push_back(i);
    const std::wstring with = items.empty() ? L"" : L" and " + std::to_wstring(items.size()) + (items.size() == 1 ? L" item" : L" items");
    delete_with_undo(to_wide(shelf.name) + with + L" deleted",
        [this, id = shelf.id]() { db_.delete_shelf(id); reload_cache(); },
        [this, shelf, items]() {
            db_.upsert_shelf(shelf);
            for (const auto& i : items) db_.upsert_shelf_item(i);
            shelf_id_ = shelf.id;
            reload_cache();
        });
}

void AppWindow::open_edit_category_rule(const CategoryRule& rule) {
    // With a change waiting, the rule as it will be
    const categories::RuleChange* change = waiting_change(rule.id);
    const CategoryRule r = change && !change->remove ? change->to : rule;
    editing_id_ = r.id;
    set_rule_fields(r.rules);
    in_cat_rule_name_ = to_wide(r.name);
    in_cat_name_ = to_wide(r.category.empty() ? "Work" : r.category);
    if (r.category == "Mindless Drift") comp_cat_bucket_ = 3;
    else if (r.bucket == LifeBucket::Hobby) comp_cat_bucket_ = 1;
    else if (r.bucket == LifeBucket::Fun) comp_cat_bucket_ = 2;
    else comp_cat_bucket_ = 0;
    comp_limited_ = r.has_limit();
    in_limit_mins_ = comp_limited_ ? std::to_wstring(r.daily_limit_sec / 60) : L"15";
    comp_checkin_min_ = std::max(0, r.checkin_every_sec / 60);
    comp_off_duty_ = r.allow_off_duty;
    open_modal(ModalKind::EditCategoryRule, /*keep_edit_state=*/true);
}

void AppWindow::open_quick_categorize(const std::string& label, bool is_site,
                                      const std::string& current_cat, LifeBucket current_bucket) {
    // The rule it falls under opens, or a new one for it
    for (const auto& r : category_rules_) {
        if (rule_match::names_activity(r.rules, label, is_site)) {
            open_edit_category_rule(r);
            return;
        }
    }
    CategoryRule fresh{};
    fresh.rules = rule_match::rules_for_activity(label, is_site);
    if (rule_match::has_rules(fresh.rules)) fresh.name = categories::default_name(fresh.rules);
    fresh.category = (current_cat.empty() || current_cat == "Uncategorized") ? "Work" : current_cat;
    fresh.bucket = current_bucket;
    open_edit_category_rule(fresh);
}

void AppWindow::close_modal() {
    win_tel_.stop_calibration();
    editing_id_.clear();
    modal_submit_attempted_ = false;
    mm_.open = false;
    suggest_ = AppSuggest{};
    rule_windows_.clear();
    rule_apps_.clear();
    after_exit_ = nullptr;
    modal_ = ModalKind::None;
    modal_anim_ = 0.0f;
    modal_scroll_y_ = 0.0f;
    modal_scroll_target_ = 0.0f;
    strict_help_pinned_ = false;
    strict_help_hovered_ = false;
    dragging_modal_scrollbar_ = false;
    focused_field_ = TextFieldId::None;
    focused_btn_hash_ = 0;
    footer_btn_hashes_.clear();
    caret_to_end();
    request_redraw();
}

// The computer slept, or Lucent did not run for another reason. The clock may have changed its time zone meanwhile.
void AppWindow::woke_up(int64_t now_s, int64_t since_s) {
    _tzset();
    take_missed(sched_.collect_missed_reminders(now_s, since_s));
}

void AppWindow::on_one_second_tick() {
    const int64_t now_s = now_epoch();
    // The real seconds since the last tick. A gap in them is sleep: nothing ran, and nobody was there.
    constexpr int kAsleepSec = 10;
    const uint64_t ms = GetTickCount64();
    const int passed = qa_mode_ || tick_ms_ == 0 ? 1 : static_cast<int>(std::min<uint64_t>((ms - tick_ms_) / 1000, 10ull * 365 * 86400));
    tick_ms_ = tick_ms_ == 0 ? ms : tick_ms_ + static_cast<uint64_t>(passed) * 1000;
    const bool asleep = passed >= kAsleepSec;
    const int64_t since_s = std::exchange(ticked_s_, now_s);
    if (!qa_mode_ && !memory_db_ && since_s > 0 && (asleep || now_s - since_s >= 55)) woke_up(now_s, since_s);

    // A new day starts the daily limits over, whether or not input statistics are on
    if (const std::string today_b = sched_.day_bucket(now_s); telemetry_.day_bucket != today_b) {
        telemetry_.day_bucket = today_b;
        telemetry_.mouse_meters_today = 0.0;
        telemetry_.keystrokes_today = 0;
        telemetry_.clicks_today = 0;
        telemetry_.focus_seconds_today = 0;
        telemetry_dirty_ = true;
        refresh_service_usage_cache();
        days_off_ = db_.days_off(today_b);
    }
    if (end_off_duty_if_over(settings_, telemetry_.day_bucket)) persist_settings();
    apply_waiting_changes(now_s);
    if (!qa_mode_ && !memory_db_ && new_version_.check()) request_redraw();

    // 1. Drain zero-hook Raw Input telemetry (RAM-only atomics; zero SQLite writes here!)
    if (settings_.input_stats_enabled) {
        win_tel_.refresh_cached_state();
        auto d = win_tel_.drain();
        if (d.mouse_meters > 0.0) {
            telemetry_.mouse_meters_today += d.mouse_meters;
            telemetry_.mouse_meters_total += d.mouse_meters;
            telemetry_dirty_ = true;
        }
        if (d.has_move_samples) {
            for (size_t i = 0; i < SqliteStore::PersistedTelemetry::kHeatCells; ++i) {
                if (d.move_cells[i] > 0) {
                    telemetry_.move_grid[i] += static_cast<float>(d.move_cells[i]);
                }
            }
            move_heat_dirty_ = true;
            telemetry_dirty_ = true;
        }
        if (d.has_click_samples) {
            for (size_t i = 0; i < SqliteStore::PersistedTelemetry::kHeatCells; ++i) {
                if (d.click_cells[i] > 0) {
                    telemetry_.click_grid[i] += static_cast<float>(d.click_cells[i]);
                }
            }
            click_heat_dirty_ = true;
            telemetry_dirty_ = true;
        }
        if (d.clicks > 0) {
            telemetry_.clicks_today += d.clicks;
            telemetry_.clicks_total += d.clicks;
            telemetry_dirty_ = true;
        }
        if (d.total_keys > 0) {
            telemetry_.keystrokes_today += d.total_keys;
            telemetry_.keystrokes_total += d.total_keys;
            for (size_t i = 0; i < telemetry_.key_heat.size(); ++i) {
                telemetry_.key_heat[i] += d.key_buckets[i];
            }
            telemetry_dirty_ = true;
        }
        if (sched_.session().active && sched_.session().running && passed > 0) {
            telemetry_.focus_seconds_today += asleep ? 1 : passed;
            telemetry_dirty_ = true;
        }
    }

    // 2. Phase 4 & 5: Sample active window / browser domain / AFK + Service Quota spans + Guard Shield
    if (!qa_mode_) {
        sample_activity_and_guard(/*from_win_event=*/false);
        sync_browser_guard_policy();
    }

    if (!in_tray_ && modal_ == ModalKind::Terminals) request_redraw(); // its preview follows what is open

    // 3. Single batched WAL transaction every 60s ONLY when dirty (0 disk writes when idle!)
    if (++periodic_flush_sec_ >= 60) {
        periodic_flush_sec_ = 0;
        flush_dirty_state(/*finalize_open_intervals=*/false);
    }

    // Refresh cached Activity / Progress summary periodically only when Statistics tab is visible
    if (!in_tray_ && page_ == NavPage::Stats && (stats_mode_ == 0 || stats_mode_ == 1)) {
        if (++activity_ui_refresh_sec_ >= 3) {
            activity_ui_refresh_sec_ = 0;
            if (stats_mode_ == 0) refresh_progress_summary();
            else refresh_activity_summary();
        }
    }

    // 4. Scheduler tick (active timer + scheduled clock reminders — always active in tray!)
    auto res = sched_.tick(passed, now_s, asleep ? 1 : passed);
    take_missed({{}, std::move(res.missed)});
    if (res.soft_block_ended) {
        if (!prompts_on_) play_pad_preview(sched_.session().pad);
        if (modal_ == ModalKind::PauseBlock) close_modal();
    }
    if (!res.fired_reminders.empty()) {
        dispatch_reminders(res.fired_reminders);
    }
    sched_.save_session(now_s); // writes only when a block started, ended or changed

    // 5. Event-Anchored Habit Trigger: Returning from >15m idle
    const uint32_t idle = PlatformWin::idle_seconds();
    if (static_cast<int64_t>(prev_idle_sec_) + (asleep ? passed : 0) >= 900 && idle < 10) {
        auto evs = sched_.fire_anchor_event(TriggerType::IdleReturn15m, now_s);
        if (!evs.empty()) dispatch_reminders(evs);
    }
    prev_idle_sec_ = idle;

    if (prompts_on_ && !qa_mode_) {
        offer_prompts(now_s, idle, passed, asleep);
        save_waiting();
    }
    refresh_sightline();
    // Only redraw if visible AND a live readout (Today timer or Stats) changed!
    if (!in_tray_ && (page_ == NavPage::Today || page_ == NavPage::Stats)) {
        request_redraw();
    }
    // The calendar's clock line moves once a minute
    if (!in_tray_ && page_ == NavPage::Schedule) {
        const int minute = static_cast<int>((now_s - local_epoch_at(local_day_of(now_s), 0)) / 60);
        if (minute != cal_minute_) {
            cal_minute_ = minute;
            request_redraw();
        }
    }
}

void AppWindow::dispatch_guard_check(const GuardTarget& tgt) {
    const ActiveSession& s = sched_.guarded();
    dispatch_async_gemini_check(GuardEngine::session_context_cluster(s),
                                s.description, s.tiny_action, tgt);
}

void AppWindow::sample_activity_and_guard(bool from_win_event) {
    const int64_t now_s = now_epoch();
    const std::string day_b = sched_.day_bucket(now_s);

    const HWND front = GetForegroundWindow();
    const bool on_shield = front && guard_overlay_.is_visible() && front == guard_overlay_.hwnd();

    guard_cache_.expire_once(sched_.guarded(), day_b, &db_);
    // Offline blocks belong to the running focus block only
    if (!sched_.session().active) {
        offline_blocked_.clear();
        guard_cache_.forget_uncertain();
    }

    // Time in front of a block card is recorded for nothing
    if (!on_shield) {
        live_snap_ = while_watching(activity_watcher_.capture_snapshot(now_s, settings_.afk_threshold_sec), now_s);
        live_fg_.exe_name = live_snap_.app_exe;
        live_fg_.window_title = live_snap_.window_title;
    }

    // A. Phase 4 ActivityWatch-grade coalesced event tracking (0 SQLite writes while in same window)
    if (settings_.activity_tracking_enabled && !on_shield) {
        ActivitySample sample{};
        sample.now_epoch_s = now_s;
        sample.day_bucket = day_b;
        sample.app_exe = rule_match::app_label(live_snap_.program, live_snap_.app_exe);
        sample.window_title = live_snap_.window_title;
        sample.domain = live_snap_.domain;
        sample.url = live_snap_.url;
        sample.is_afk = live_snap_.is_afk;

        auto finished = activity_tracker_.on_sample(sample, category_rules_);
        if (finished.has_value()) {
            ActivityEvent fin = *finished;
            db_.upsert_activity_event(fin);
            if (!in_tray_ && page_ == NavPage::Stats && (stats_mode_ == 0 || stats_mode_ == 1)) {
                if (stats_mode_ == 0) refresh_progress_summary();
                else refresh_activity_summary();
            }
        }
    }

    // B. Phase 5 Automatic Service Quota accounting & live Guard enforcement
    // With our own cover in front, the window under it is judged: it lifts as soon as its reason is gone.
    // That window's time is not counted. A reminder never comes to the front.
    const bool under_ours = on_shield;
    LiveWindowSnapshot snap = live_snap_;
    if (under_ours) {
        const HWND under = guard_overlay_.is_visible() ? guard_overlay_.blocked_hwnd() : last_app_hwnd_;
        if (!under || !IsWindow(under) || !IsWindowVisible(under) || IsIconic(under)) {
            if (guard_overlay_.is_visible()) guard_overlay_.dismiss(); // closed or minimized meanwhile
            under_ours_idle(now_s, day_b);
            return;
        }
        snap = activity_watcher_.capture_snapshot(now_s, settings_.afk_threshold_sec, under);
        if (snap.is_afk) { // a cover stays while nobody is there
            under_ours_idle(now_s, day_b);
            return;
        }
    } else {
        last_app_hwnd_ = front;
    }

    const GuardTarget tgt = snap.target();

    const std::vector<CategoryRule> rules = rules_in_force();
    const auto matched_svc = snap.is_afk ? std::nullopt : GuardEngine::find_matching_service(rules, tgt);
    const CategoryRule* svc = matched_svc ? &matched_svc->service : nullptr;
    if (!snap.is_afk && !tgt.app_exe.empty() && text::to_lower_ascii(tgt.app_exe) != "lucent.exe") last_target_ = tgt;
    if (!in_tray_ && page_ == NavPage::Stats && stats_mode_ == 2) refresh_last_window();

    // Build effective used-seconds map (cached DB seconds + unflushed live RAM delta)
    std::unordered_map<std::string, int64_t> eff_used = service_used_sec_;
    if (svc) {
        eff_used[svc->id] += guard_engine_.open_span_extra_seconds(svc->id, day_b);
    }

    const bool util_open = (utility_unlock_until_epoch_ > now_s);
    const GuardDecision dec = snap.is_afk
        ? GuardDecision{}
        : GuardEngine::evaluate(tgt, sched_.guarded(), rules, eff_used, guard_cache_, util_open,
                                &offline_blocked_);

    if (dec.source == "helium" && GuardEngine::list_approval(db_, guard_cache_, sched_.guarded(), tgt)) reload_allowed(sched_.guarded().task_id);

    // What a block allows is never blocked, but its time counts toward the limit like any other
    const bool block_allows = dec.source == "task-whitelist";
    // Usage check-in: at each mark the service's timer pauses until the check-in is answered
    int checkin_mark = 0;
    if (settings_.guard_enforcement_enabled && svc && !block_allows && GuardEngine::allowed_within_limit(dec)) {
        checkin_mark = checkins_.due(*svc, dec.quota_used_sec, day_b);
    }
    set_pending_checkin(checkin_mark > 0 ? svc->id : std::string(), checkin_mark);

    // Away is noticed after some minutes without input, which are given back. After longer than that it was a video
    // that ended, watched until now.
    const auto idle = static_cast<int64_t>(PlatformWin::idle_seconds());
    auto finished_span = guard_engine_.tick_usage_span(
        now_s, day_b, db_.device_id(), (checkin_mark > 0 || under_ours) ? std::nullopt : matched_svc, rule_match::activity_app(tgt),
        snap.is_afk, /*contextual_exempt=*/false, idle <= settings_.afk_threshold_sec + 15 ? idle : 0);
    if (finished_span.has_value()) {
        db_.add_usage_span(*finished_span);
        refresh_service_usage_cache();
    }

    // A browser whose extension reports to Lucent shows blocks and check-ins in its own tabs, so its
    // window is never covered, even while a page is still loading or not reported yet. What the extension
    // cannot show is covered here: private windows it may not run in, and rules that name the browser's own .exe.
    const bool in_tabs = snap.ext_browser;
    const bool by_app_rule = in_tabs && (dec.source == "quota" || dec.source == "tier0-drift" || checkin_mark > 0) &&
                             GuardEngine::decided_by_app_rule(dec, rules, tgt);
    const bool shown_in_tab = in_tabs && !by_app_rule;

    // Trigger optional async Gemini Decision-2 check for ambiguous targets during Focused/Lockdown blocks.
    // The extension asks for its own tabs (process_browser_actions): a window title may be of another page.
    if (settings_.guard_enforcement_enabled && dec.needs_ai_check && gemini_key_available_ && !snap.is_afk && !in_tabs) {
        dispatch_guard_check(tgt);
    }

    const auto unmute = [&]() {
        if (!snap.app_exe.empty() && audio_muter_.is_muted_by_us(snap.app_exe)) audio_muter_.unmute_app(snap.app_exe);
    };
    // The card goes over its window but under an unanswered reminder
    const auto show_card = [&](const GuardShieldEvent& ev) {
        if (guard_overlay_.is_visible()) guard_overlay_.dismiss(/*immediate=*/true);
        guard_overlay_.show_shield(ev);
        reminder_win_.bring_to_front();
    };
    const bool can_cover = snap.fg_hwnd && snap.fg_hwnd != hwnd_;
    const bool enforce = settings_.guard_enforcement_enabled && !snap.is_afk;

    if (checkin_mark > 0) {
        if (shown_in_tab) {
            if (guard_overlay_.is_visible()) guard_overlay_.dismiss();
        } else if (guard_overlay_.showing_checkin() && guard_overlay_.blocked_hwnd() == snap.fg_hwnd) {
            // Back on the paused app: the check-in stays in front until it is answered
            if (!under_ours) {
                guard_overlay_.bring_to_front();
                reminder_win_.bring_to_front();
            }
        } else if (can_cover) {
            GuardShieldEvent cev{};
            cev.blocked_hwnd = snap.fg_hwnd;
            cev.app_exe = snap.app_exe;
            cev.program = snap.program;
            cev.domain = snap.domain;
            cev.url = snap.url;
            cev.window_title = snap.window_title;
            cev.target_label = svc->name;
            cev.prompt = GuardEngine::checkin_prompt(*svc, dec.quota_used_sec);
            cev.service_id = svc->id;
            cev.checkin_mark = checkin_mark;
            show_card(cev);
        }
    } else if (!enforce || dec.verdict != GuardVerdict::Block || shown_in_tab) {
        // An allowed window, a tab that shows its own block, AFK, or Guard off: no card here.
        // An unanswered check-in comes back when its app does.
        if (guard_overlay_.is_visible()) {
            guard_overlay_.dismiss();
            if (on_shield) SetForegroundWindow(snap.fg_hwnd);
        }
        last_shielded_hwnd_ = nullptr;
        if (!snap.is_afk) unmute();
    } else if (can_cover) {
        // Without the extension a browser's site is only guessed, so the card may name it but limits don't
        const std::string site = GuardEngine::enrich_target(tgt).domain;
        const std::string label = !dec.matched_service_name.empty() ? dec.matched_service_name
                                : (!site.empty() ? site : tgt.app_exe);
        record_block(dec.cache_target + "|" + dec.source,
                     BlockRecord{0, "", 0, rule_match::activity_app(tgt), label, snap.window_title, dec.source, dec.reason, ""});
        const bool covered = guard_overlay_.is_visible() && !guard_overlay_.showing_checkin() &&
                             guard_overlay_.blocked_hwnd() == snap.fg_hwnd;
        const std::string shield_key = rule_match::activity_app(tgt) + "|" + snap.domain + "|" + dec.source;
        const bool cooldown_ok = (snap.fg_hwnd != last_shielded_hwnd_) ||
                                 (shield_key != last_shield_key_) ||
                                 (now_s - last_shield_epoch_s_ >= 10);
        if (covered || cooldown_ok) {
            if (!covered) {
                last_shielded_hwnd_ = snap.fg_hwnd;
                last_shield_epoch_s_ = now_s;

                // Mute the blocked app's Windows Core Audio sessions
                DWORD blocked_pid = 0;
                GetWindowThreadProcessId(snap.fg_hwnd, &blocked_pid);
                audio_muter_.mute_app(blocked_pid, snap.app_exe);
            }
            last_shield_key_ = shield_key;
            const bool muted_now = audio_muter_.is_muted_by_us(snap.app_exe);

            // Show 8x downscaled + 4px Gaussian (~32px) blurred overlay directly over the blocked window
            // with the Guard Shield dialog floating above it!
            GuardShieldEvent sev{};
            sev.blocked_hwnd = snap.fg_hwnd;
            sev.app_exe = snap.app_exe;
            sev.program = snap.program;
            sev.domain = site;
            sev.url = snap.url;
            sev.window_title = snap.window_title;
            sev.task_id = sched_.guarded().task_id;
            sev.target_label = label;
            sev.prompt = GuardEngine::block_prompt(dec, sev.target_label, sched_.guarded(),
                                                   svc ? svc->checkin_every_sec : 0,
                                                   muted_now ? "Sound is muted." : "");
            sev.context_cluster = GuardEngine::session_context_cluster(sched_.guarded());
            // Same enriched key evaluate() reads, so an approved appeal's pin actually lifts the block
            sev.cache_target = !dec.cache_target.empty()
                ? dec.cache_target
                : GuardEngine::build_cache_target(GuardEngine::enrich_target(tgt));
            sev.allow_once_enabled = false;
            sev.appeal_enabled = true;
            sev.audio_muted = muted_now;
            if (covered) guard_overlay_.update_shield(sev);
            else show_card(sev);
        }
    }

    if (from_win_event && !in_tray_ && page_ == NavPage::Stats && stats_mode_ <= 2) {
        request_redraw();
    }
}

// Our own card or a reminder is in front with nothing to judge under it: no limit's time runs.
void AppWindow::under_ours_idle(int64_t now_s, const std::string& day_b) {
    if (auto span = guard_engine_.tick_usage_span(now_s, day_b, db_.device_id(), std::nullopt, "", true, false)) {
        db_.add_usage_span(*span);
        refresh_service_usage_cache();
    }
}

void AppWindow::sync_browser_guard_policy() {
    const int64_t now_s = now_epoch();
    const std::string day_b = sched_.day_bucket(now_s);

    BrowserGuardPolicy pol{};
    pol.enforcement_enabled = settings_.guard_enforcement_enabled;
    pol.utility_unlocked = (utility_unlock_until_epoch_ > now_s);
    pol.session = sched_.guarded();
    pol.used_sec_by_service = service_used_sec_;
    for (auto& [id, used] : pol.used_sec_by_service) used += guard_engine_.open_span_extra_seconds(id, day_b);
    pol.category_rules = rules_in_force();
    // Shared, not copied: the verdicts change far less often than once a second
    if (!browser_cache_ || browser_cache_rev_ != guard_cache_.revision()) {
        auto copy = std::make_shared<DecisionCache>();
        for (const auto& e : guard_cache_.list_entries(guard_cache_.size())) copy->put(e, nullptr);
        browser_cache_ = std::move(copy);
        browser_cache_rev_ = guard_cache_.revision();
    }
    pol.cache = browser_cache_;
    pol.offline_blocked = offline_blocked_;
    pol.checkin_service_id = checkin_service_id_;
    pol.checkin_mark = checkin_mark_;
    activity_watcher_.update_guard_policy(std::move(pol));
}

void AppWindow::set_pending_checkin(const std::string& service_id, int mark) {
    if (service_id == checkin_service_id_ && mark == checkin_mark_) return;
    checkin_service_id_ = service_id;
    checkin_mark_ = service_id.empty() ? 0 : mark;
    sync_browser_guard_policy();
}

void AppWindow::answer_checkin(const std::string& service_id, int mark) {
    if (service_id.empty() || mark <= 0) return;
    checkins_.acknowledge(service_id, mark);
    if (service_id == checkin_service_id_ && mark >= checkin_mark_) set_pending_checkin(std::string(), 0);
}

void AppWindow::process_browser_actions() {
    auto acts = activity_watcher_.drain_browser_actions();
    for (const auto& a : acts) {
        if (a.action == "appeal") {
            GuardShieldEvent ev{};
            ev.app_exe = "browser";
            ev.url = a.url;
            ev.domain = a.domain;
            ev.window_title = a.window_title;
            ev.target_label = !a.target_label.empty() ? a.target_label : (!a.domain.empty() ? a.domain : "Web Page");
            ev.context_cluster = a.context.empty() ? GuardEngine::session_context_cluster(sched_.guarded()) : a.context;
            ev.cache_target = a.cache_target;
            ev.task_id = a.task_id.empty() ? sched_.guarded().task_id : a.task_id;
            open_guard_appeal_modal(ev);
            PlatformWin::bring_forward(hwnd_); // clicked in the browser, which still has the focus
        } else if (a.action == "blocked") {
            record_block(a.cache_target + "|" + a.source,
                         BlockRecord{0, "", 0, "browser", a.target_label, a.window_title, a.source, a.reason, ""});
        } else if (a.action == "ai_check") {
            // The tab as the extension reported it, so the verdict is saved under the key it looks up
            if (!settings_.guard_enforcement_enabled || !session_guards(sched_.guarded())) continue;
            GuardTarget tgt{};
            tgt.app_exe = "browser";
            tgt.window_title = a.window_title;
            tgt.domain = a.domain;
            tgt.url = a.url;
            dispatch_guard_check(tgt);
        } else if (a.action == "emergency_exit") {
            restore_from_tray();
            open_modal(ModalKind::EmergencyExit);
            PlatformWin::bring_forward(hwnd_);
        } else if (a.action == "checkin_keep" || a.action == "checkin_close") {
            answer_checkin(a.service_id, a.checkin_mark);
        }
    }
}

void AppWindow::handle_guard_shield_action(const GuardShieldEvent& ev, GuardShieldAction act) {
    if (act == GuardShieldAction::ReturnToFocus) {
        if (ev.blocked_hwnd && IsWindow(ev.blocked_hwnd)) {
            ShowWindowAsync(ev.blocked_hwnd, SW_MINIMIZE);
        }
        restore_from_tray();
    } else if (act == GuardShieldAction::Appeal) {
        open_guard_appeal_modal(ev);
    } else if (act == GuardShieldAction::AllowOnce) {
        guard_cache_.pin_allow(ev.context_cluster, ev.cache_target, "cache", 1.0f, &db_);
        audio_muter_.unmute_app(ev.app_exe);
        sync_browser_guard_policy();
        if (ev.blocked_hwnd && IsWindow(ev.blocked_hwnd)) {
            ShowWindowAsync(ev.blocked_hwnd, SW_RESTORE);
            SetForegroundWindow(ev.blocked_hwnd);
        }
        show_toast(L"Allowed for this focus block");
    } else if (act == GuardShieldAction::EmergencyExit) {
        audio_muter_.unmute_app(ev.app_exe);
        restore_from_tray();
        open_modal(ModalKind::EmergencyExit);
    } else if (act == GuardShieldAction::CheckinKeepUsing) {
        answer_checkin(ev.service_id, ev.checkin_mark);
        if (ev.blocked_hwnd && IsWindow(ev.blocked_hwnd)) SetForegroundWindow(ev.blocked_hwnd);
    } else if (act == GuardShieldAction::CheckinClose) {
        answer_checkin(ev.service_id, ev.checkin_mark);
        if (ev.blocked_hwnd && IsWindow(ev.blocked_hwnd)) ShowWindowAsync(ev.blocked_hwnd, SW_MINIMIZE);
    }
}

void AppWindow::refresh_gemini_key_status() {
    gemini_key_available_ = !qa_mode_ && GeminiWinHttp::has_api_key();
}

void AppWindow::reload_allowed(const std::string& task_id) {
    if (auto updated = db_.get_task(task_id)) {
        if (sched_.is_session_task(task_id)) sched_.guarded().allowed = updated->allowed;
    }
    tasks_ = db_.list_tasks();
    sync_browser_guard_policy();
}

void AppWindow::open_guard_appeal_modal(const GuardShieldEvent& ev) {
    appeal_event_ = ev;
    in_appeal_reason_.clear();
    appeal_pending_ = false;
    appeal_feedback_.clear();
    appeal_feedback_ok_ = false;
    appeal_always_ = appeal_done_ = false;
    restore_from_tray();
    open_modal(ModalKind::GuardAppeal);
}

void AppWindow::AiInbox::deliver(HWND target, const std::function<void(AiInbox&)>& put) {
    std::lock_guard<std::mutex> lock(mu);
    if (closed) return;
    put(*this);
    PostMessageW(target, kMsgGeminiResult, 0, 0);
}

void AppWindow::AiInbox::close() {
    std::lock_guard<std::mutex> lock(mu);
    closed = true;
}

void AppWindow::submit_guard_appeal() {
    if (appeal_pending_) return;
    if (appeal_done_) return leave_appeal();
    const std::string reason = PlatformWin::to_utf8(in_appeal_reason_);
    if (reason.size() < 4) {
        appeal_feedback_ = L"Add a short reason this is needed for the block.";
        appeal_feedback_ok_ = false;
        request_redraw();
        return;
    }
    refresh_gemini_key_status();
    if (!gemini_key_available_) {
        appeal_feedback_ = L"AI review is off. Add gemini_api_key to lucent.cfg to turn it on.";
        appeal_feedback_ok_ = false;
        request_redraw();
        return;
    }

    appeal_pending_ = true;
    appeal_feedback_.clear();
    request_redraw();

    const GuardShieldEvent ev = appeal_event_;
    const std::string ctx = ev.context_cluster.empty() ? GuardEngine::session_context_cluster(sched_.guarded()) : ev.context_cluster;
    const std::string description = sched_.guarded().description, step = sched_.guarded().tiny_action;
    const std::string target_desc = !ev.url.empty()
        ? (ev.url + (ev.window_title.empty() ? "" : (" (" + ev.window_title + ")")))
        : (!ev.domain.empty() ? (ev.domain + " - " + ev.window_title) : (ev.target().app_exe + " - " + ev.window_title));
    const std::string rebuttal = "Target: " + target_desc + ". User reason: " + reason;

    HWND target_hwnd = hwnd_;

    std::thread([inbox = ai_, target_hwnd, ev, ctx, description, step, rebuttal, always = appeal_always_]() {
        const std::string h_req = GeminiClient::build_helium_appeal_request(ctx, description, step, rebuttal, 0.50f, always);
        auto h_resp = GeminiWinHttp::post_json(GeminiClient::helium_endpoint(), h_req);
        PendingAppealResult out{};
        out.event = ev;
        out.asked_always = always;
        if (h_resp.has_value()) {
            out.network_ok = true;
            const auto vr = GeminiClient::parse_verification_response(*h_resp, true);
            out.passed = vr.passed;
            out.always = always && vr.always; // never more than was asked
            out.reasoning = vr.reasoning;
        }
        inbox->deliver(target_hwnd, [&](AiInbox& in) { in.appeals.push_back(std::move(out)); });
    }).detach();
}

void AppWindow::dispatch_async_gemini_check(const std::string& ctx, const std::string& description, const std::string& step,
                                            const GuardTarget& tgt) {
    if (qa_mode_ || !gemini_key_available_ || !hwnd_) return;
    // Key on the enriched target, exactly as GuardEngine::evaluate() looks it up
    const GuardTarget etgt = GuardEngine::enrich_target(tgt);
    const std::string target_key = GuardEngine::build_cache_target(etgt);
    if (target_key.empty()) return; // nothing identifiable to judge
    const std::string norm = DecisionCache::normalize_key(ctx, target_key);
    const int64_t now_s = now_epoch();

    {
        std::lock_guard<std::mutex> lock(ai_->mu);
        if (auto it = ai_->inflight.find(norm); it != ai_->inflight.end() && (now_s - it->second) < 30) {
            return;
        }
        ai_->inflight[norm] = now_s;
    }

    // Describe the page as the user sees it (cleaned title, no browser name), not the raw window
    const std::string url_or_app = !etgt.url.empty() ? etgt.url : (!etgt.domain.empty() ? etgt.domain : etgt.app_exe);
    const std::string title = etgt.window_title;
    const std::string active_task_id = sched_.guarded().task_id;
    HWND target_hwnd = hwnd_;

    std::thread([inbox = ai_, target_hwnd, ctx, description, step, tgt, active_task_id, url_or_app, title, target_key, norm]() {
        const std::string req_json = GeminiClient::build_guard_decision_request(ctx, description, step, url_or_app, title);
        auto resp = GeminiWinHttp::post_json(GeminiClient::decisions_endpoint(), req_json);
        if (resp.has_value() && GeminiClient::is_valid_decision_response(*resp)) {
            // Uncertain results (< 0.70) block by default; Tier 4 runs only if the user appeals
            const GuardEntry ge = GuardEngine::resolve_tier3_entry(
                GeminiClient::parse_guard_decision_response(ctx, target_key, *resp));
            inbox->deliver(target_hwnd, [&](AiInbox& in) {
                in.inflight.erase(norm);
                in.completed.push_back(PendingGeminiResult{ge, tgt, active_task_id, norm});
            });
        } else {
            // Any failure (no network, timeout, HTTP error, bad key) blocks the target in memory.
            // The in-flight timestamp stays, so the next retry waits out the 30 s throttle.
            inbox->deliver(target_hwnd, [&](AiInbox& in) { in.failed.push_back(PendingGeminiFailure{norm}); });
        }
    }).detach();
}

void AppWindow::dispatch_async_helium_exit_reflection(int64_t exit_row_id,
                                                        const std::string& task_title,
                                                        const std::string& justification,
                                                        const std::vector<EmergencyExitRecord>& prior_exits) {
    if (qa_mode_ || !gemini_key_available_ || !hwnd_ || exit_row_id <= 0 || prior_exits.empty()) return;
    HWND target_hwnd = hwnd_;

    std::thread([inbox = ai_, target_hwnd, exit_row_id, task_title, justification, prior_exits]() {
        const std::string req_json = GeminiClient::build_helium_exit_request(task_title, justification, prior_exits);
        auto resp = GeminiWinHttp::post_json(GeminiClient::helium_endpoint(), req_json);
        if (!resp.has_value()) return;
        const std::string reflection = GeminiClient::parse_helium_text(*resp);
        if (reflection.empty()) return;
        inbox->deliver(target_hwnd, [&](AiInbox& in) { in.exit_reflections.push_back(PendingExitReflection{exit_row_id, reflection}); });
    }).detach();
}

LiveWindowSnapshot AppWindow::while_watching(LiveWindowSnapshot away, int64_t now_s) {
    if (!away.is_afk) return away;
    LiveWindowSnapshot seen = activity_watcher_.capture_snapshot(now_s, std::numeric_limits<int>::max());
    const GuardTarget t = seen.target();
    if (seen.app_exe.empty()) return away;
    if (count_idle_.matches(t)) return seen;
    // Otherwise only a browser: music in an app is no sign of anyone there
    if (!ActivityTracker::is_browser_exe(seen.app_exe) || !GuardEngine::find_matching_service(rules_in_force(), t)) return away;
    // The extension knows whether this very tab plays; otherwise the browser as a whole is asked
    const bool plays = seen.tab_audible >= 0 ? seen.tab_audible > 0 : audio_muter_.is_playing(seen.app_exe);
    return plays ? seen : away;
}

std::vector<CategoryRule> AppWindow::rules_in_force() const {
    return categories::in_force(category_rules_, settings_.off_duty);
}

void AppWindow::approve_appeal(const PendingAppealResult& res) {
    const GuardShieldEvent& ev = res.event;
    const GuardTarget tgt = ev.target();
    // For good, it joins the task's allowed apps and sites, the one place it is kept: taken out there, it is judged
    // again. Otherwise the app is pinned, whatever its window shows. Of a website, only this page either way.
    const bool web = GuardEngine::is_web_target(tgt), listed = res.always && db_.allow_for_task(ev.task_id, tgt);
    const std::string once = res.always ? std::string() : GuardEngine::once_scope(sched_.guarded(), sched_.day_bucket(now_epoch()));
    if (listed) reload_allowed(ev.task_id);
    else guard_cache_.pin_allow(ev.context_cluster, GuardEngine::appeal_target(tgt, ev.cache_target), "helium", 0.94f, &db_, once);

    if (!ev.app_exe.empty() && ev.app_exe != "browser") audio_muter_.unmute_app(ev.app_exe);
    if (guard_overlay_.is_visible()) guard_overlay_.dismiss();
    sync_browser_guard_policy();

    const std::wstring until = sched_.session().active ? std::wstring(L"until this block ends") : L"until " + reset_time_label();
    if (res.asked_always && !res.always && modal_ == ModalKind::GuardAppeal) {
        appeal_feedback_ = L"Allowed once, " + until + L". " + to_wide(res.reasoning);
        appeal_feedback_ok_ = true;
        appeal_done_ = true;
        request_redraw();
        return;
    }
    leave_appeal();
    show_toast(listed ? L"Always allowed: " + (web ? std::wstring(L"this page") : to_wide(tgt.app_exe)) + L" was added to the block’s allowed apps and sites"
               : res.always ? std::wstring(L"Always allowed") : L"Allowed " + until);
}

void AppWindow::leave_appeal() {
    const HWND blocked = appeal_event_.blocked_hwnd;
    appeal_done_ = false;
    if (modal_ == ModalKind::GuardAppeal) close_modal();
    if (blocked && IsWindow(blocked)) {
        ShowWindowAsync(blocked, SW_RESTORE);
        SetForegroundWindow(blocked);
    }
}

void AppWindow::process_completed_gemini_results() {
    std::deque<PendingGeminiResult> batch;
    std::deque<PendingExitReflection> reflections;
    std::deque<PendingAppealResult> appeals;
    std::deque<PendingGeminiFailure> failures;
    {
        std::lock_guard<std::mutex> lock(ai_->mu);
        batch.swap(ai_->completed);
        reflections.swap(ai_->exit_reflections);
        appeals.swap(ai_->appeals);
        failures.swap(ai_->failed);
    }
    if (!failures.empty()) {
        // Tier 3 unreachable: block these targets in memory only (never written to the DecisionCache)
        for (const auto& f : failures) {
            if (sched_.session().active) {
                offline_blocked_.insert(f.norm_key);
            }
        }
        sync_browser_guard_policy();
    }
    if (!batch.empty()) {
        for (const auto& item : batch) {
            guard_cache_.put(item.entry, &db_);
            // Gemini reachable again: the real verdict replaces any offline block
            offline_blocked_.erase(item.norm_key);
        }
        sync_browser_guard_policy();
    }
    // Act on the new verdicts now: cover the window, or lift the cover it is under
    if (!qa_mode_ && (!batch.empty() || !failures.empty())) sample_activity_and_guard(/*from_win_event=*/false);
    if (!appeals.empty()) {
        for (const auto& res : appeals) {
            appeal_pending_ = false;
            if (!res.network_ok) {
                appeal_feedback_ = L"AI review is unreachable. Check the network connection and the key in lucent.cfg.";
                appeal_feedback_ok_ = false;
                request_redraw();
                continue;
            }
            if (!res.passed) {
                appeal_feedback_ = to_wide(res.reasoning.empty() ? "Appeal declined." : res.reasoning);
                appeal_feedback_ok_ = false;
                request_redraw();
                continue;
            }

            approve_appeal(res);
        }
    }
    if (!reflections.empty()) {
        for (const auto& ref : reflections) {
            db_.update_emergency_exit_reflection(ref.exit_row_id, ref.reflection);
            show_toast(to_wide(ref.reflection));
        }
        exits_ = db_.list_emergency_exits(10);
        request_redraw();
    }
}

bool AppWindow::step_animations(float dt) {
    bool active = false;
    const bool anim_on = animations_enabled();

    const float target_nav_y = ui::theme::kNavTop + static_cast<int>(page_) * ui::theme::kNavStep;
    if (!anim_on) {
        nav_pill_y_ = target_nav_y;
        page_anim_ = 1.0f;
        modal_anim_ = (modal_ != ModalKind::None) ? 1.0f : 0.0f;
        tune_modal_anim_ = tune_open_modal_ ? 1.0f : 0.0f;
    } else {
        if (std::abs(nav_pill_y_ - target_nav_y) > 0.1f) {
            nav_pill_y_ = exp_lerp(nav_pill_y_, target_nav_y, 24.0f, dt);
            active = true;
        }
        if (page_anim_ < 1.0f) {
            page_anim_ = std::min(1.0f, page_anim_ + dt * 7.5f);
            active = true;
        }
        const float modal_target = (modal_ != ModalKind::None) ? 1.0f : 0.0f;
        if (std::abs(modal_anim_ - modal_target) > 0.005f) {
            modal_anim_ = exp_lerp(modal_anim_, modal_target, 22.0f, dt);
            active = true;
        }
        const float tm_target = tune_open_modal_ ? 1.0f : 0.0f;
        if (std::abs(tune_modal_anim_ - tm_target) > 0.004f) {
            tune_modal_anim_ = exp_lerp(tune_modal_anim_, tm_target, 20.0f, dt);
            active = true;
        }
    }

    const float max_scroll = std::max(0.0f, content_height_ - viewport_height_);
    scroll_target_ = std::clamp(scroll_target_, 0.0f, max_scroll);
    if (!anim_on || std::abs(scroll_y_ - scroll_target_) <= 0.25f) {
        scroll_y_ = scroll_target_;
    } else {
        scroll_y_ = exp_lerp(scroll_y_, scroll_target_, 22.0f, dt);
        active = true;
    }

    const float max_cscroll = std::max(0.0f, cal_content_h_ - cal_viewport_h_);
    cal_scroll_target_ = std::clamp(cal_scroll_target_, 0.0f, max_cscroll);
    if (!anim_on || std::abs(cal_scroll_y_ - cal_scroll_target_) <= 0.25f) {
        cal_scroll_y_ = cal_scroll_target_;
    } else {
        cal_scroll_y_ = exp_lerp(cal_scroll_y_, cal_scroll_target_, 22.0f, dt);
        active = true;
    }

    const float max_mscroll = std::max(0.0f, modal_content_h_ - modal_viewport_h_);
    modal_scroll_target_ = std::clamp(modal_scroll_target_, 0.0f, max_mscroll);
    if (!anim_on || std::abs(modal_scroll_y_ - modal_scroll_target_) <= 0.25f) {
        modal_scroll_y_ = modal_scroll_target_;
    } else {
        modal_scroll_y_ = exp_lerp(modal_scroll_y_, modal_scroll_target_, 22.0f, dt);
        active = true;
    }

    for (const auto& b : buttons_) {
        const bool hov = b.enabled && pt_in_rect(mouse_x_, mouse_y_, b.rect);
        auto it = hover_anim_.find(b.hash);
        const float cur = (it != hover_anim_.end()) ? it->second : 0.0f;
        const float target = hov ? 1.0f : 0.0f;
        if (!anim_on) {
            if (target > 0.0f) hover_anim_[b.hash] = target;
            else if (it != hover_anim_.end()) hover_anim_.erase(it);
        } else if (std::abs(cur - target) > 0.01f) {
            const float next = exp_lerp(cur, target, 22.0f, dt);
            if (next <= 0.002f && target == 0.0f) {
                if (it != hover_anim_.end()) hover_anim_.erase(it);
            } else {
                hover_anim_[b.hash] = next;
                active = true;
            }
        } else if (target == 0.0f && it != hover_anim_.end()) {
            hover_anim_.erase(it);
        }
    }

    float prog_target = 0.0f;
    if (settings_.off_duty && !sched_.session().active) prog_target = 1.0f;
    else if (sched_.session().active && sched_.session().total_seconds > 0) {
        prog_target = std::clamp(1.0f - static_cast<float>(sched_.session().remaining_seconds) /
                                            static_cast<float>(sched_.session().total_seconds), 0.02f, 1.0f);
    }
    if (!anim_on) {
        prog_anim_ = prog_target;
    } else if (std::abs(prog_anim_ - prog_target) > 0.002f) {
        prog_anim_ = exp_lerp(prog_anim_, prog_target, 14.0f, dt);
        active = true;
    }

    if (motif_anim_step_ >= 0) {
        const uint64_t elapsed = GetTickCount64() - motif_play_start_ms_;
        const int step_ms = std::max(80, static_cast<int>(motif_playing_cfg_.step_sec * 1000.0f));
        const int step = static_cast<int>(elapsed / static_cast<uint64_t>(step_ms));
        motif_anim_step_ = (step >= motif_playing_cfg_.note_count + 1) ? -1 : step;
        active = true;
    }

    if (toast_until_ms_ > 0 && GetTickCount64() >= toast_until_ms_) {
        toast_until_ms_ = 0;
        toast_msg_.clear();
        toast_has_undo_ = false;
        dirty_ = true;
    }

    return active;
}

void AppWindow::dispatch_reminders(const std::vector<ReminderEvent>& evs) {
    if (evs.empty()) return;
    for (const auto& ev : evs) {
        // A block or habit due again while it still waits to be answered is asked once
        const auto same = [&](const ReminderEvent& r) { return same_source(r, ev); };
        if (reminder_win_.is_visible() && same(reminder_win_.current())) continue;
        std::erase_if(pending_reminders_, same);
        std::erase_if(missed_, same);
        pending_reminders_.push_back(ev);
    }
    if (!reminder_win_.is_visible()) {
        show_next_queued_reminder();
    }
}

void AppWindow::show_next_queued_reminder() {
    if (reminder_win_.is_visible() || plan_cover_ || quitting_) return; // Plan Today is answered first
    if (prompts_on_ && !pending_reminders_.empty() && sched_.session().active && sched_.session().soft_ended) return prompt_block_end(); // so is a block that is over
    const int64_t now_s = now_epoch();
    while (!pending_reminders_.empty()) {
        ReminderEvent ev = pending_reminders_.front();
        pending_reminders_.pop_front();
        // Queued behind another reminder while the user started this block themselves
        if (!ev.is_habit && sched_.is_session_task(ev.source_id)) continue;
        if (!ev.is_habit && !ev.source_id.empty()) { // or finished or deleted it
            const auto t = db_.get_task(ev.source_id);
            if (!t || task_completed_for_day(*t, sched_.day_bucket(now_s))) continue;
        }
        if (std::any_of(after_this_.begin(), after_this_.end(), [&](const ReminderEvent& r) { return same_source(r, ev); })) continue;
        // While a strict block runs: what Start Now does to it
        const ActiveSession& s = sched_.guarded();
        std::wstring running;
        if (session_is_strict(s)) {
            running = std::wstring(ev.is_habit ? L"Start Now pauses “" : L"Start Now ends “") + to_wide(s.title) + L"”, which has " +
                      to_wide(dur_text(std::max(1, (s.remaining_seconds + 59) / 60))) + L" left";
        }
        reminder_win_.show_reminder(ev, settings_.fullscreen_breakthrough, /*immediate_anim=*/false, to_wide(reminder_when(ev, now_s)), running);
        return;
    }
}

void AppWindow::handle_reminder_action(const ReminderEvent& ev, ReminderAction act) {
    const int64_t now_s = now_epoch();
    const ActiveSession& s = sched_.session();
    if (act != ReminderAction::Reschedule15m) {
        if (act == ReminderAction::AfterThis || (prompts_on_ && s.active && s.soft_ended)) {
            add_once(after_this_, ev); // the block that is over is asked about first
        } else if (act != ReminderAction::StartNow && !ev.is_habit && session_is_strict(sched_.guarded())) {
            pending_reminders_.push_front(ev); // a strict block was started while the card was up: ask again
        } else {
            start_reminder(ev, act == ReminderAction::Just5Min, act == ReminderAction::StartNow);
        }
    } else {
        if (!ev.is_habit && !ev.source_id.empty()) {
            const auto t = sched_.delay_task(ev.source_id, 15, now_s);
            if (t && t->snooze_count == 2 && !session_is_strict(sched_.guarded())) {
                restore_from_tray();
                open_modal(ModalKind::BarrierTriage);
                adjust_task_id_ = t->id;
            }
            reload_cache();
        } else if (ev.is_habit) {
            db_.delay_habit(ev.source_id, now_s + 15 * 60); // tick() brings it back
        }
    }
    show_next_queued_reminder();
}

bool AppWindow::start_reminder(const ReminderEvent& ev, bool tiny, bool over_strict) {
    const int64_t now_s = now_epoch();
    const bool task = !ev.is_habit && !ev.source_id.empty();
    if (task && sched_.is_session_task(ev.source_id)) return true;
    const bool ok = task ? sched_.start_task(ev.source_id, tiny, now_s, over_strict)
                         : sched_.start_ad_hoc(ev.title, ev.tiny_action, ev.launch_target, ev.bucket, ev.strictness, ev.duration_minutes, ev.pad,
                                               tiny, now_s, ev.is_habit ? "habit" : "ad_hoc", ev.is_habit ? ev.trigger_reason : "");
    if (!ok) return false;
    if (!ev.launch_target.empty() && !qa_mode_) PlatformWin::launch_target(ev.launch_target);
    reload_cache();
    return true;
}

LRESULT CALLBACK AppWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    AppWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
        self = static_cast<AppWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<AppWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->handle_message(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT AppWindow::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
    // Broadcast by Explorer when it (re)creates the taskbar; every tray icon must be added again.
    // Also sent on primary-display DPI changes, where the old icon may survive: remove it first.
    static const UINT taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    if (taskbar_created != 0 && msg == taskbar_created) {
        remove_tray_icon();
        if (settings_.close_to_tray || in_tray_) init_tray_icon();
        return 0;
    }
    // Lucent was launched again: show this window instead of starting a second copy.
    if (const UINT activate = activate_message(); activate != 0 && msg == activate) {
        if (memory_db_ || quitting_) return 0;
        restore_from_tray();
        if (!plan_open_ && modal_ == ModalKind::None) { // opened to look or to add something: ready to type
            switch_page(NavPage::Today);
            focused_field_ = TextFieldId::Capture;
            caret_to_end();
            reveal_focus_ = true;
        }
        PostMessageW(hwnd_, WM_NULL, 0, 0);  // A sent message alone does not wake the idle loop
        return kActivateAccepted;
    }

    switch (msg) {
    case WM_CLOSE:
        if (plan_cover_ && !quitting_) return 0; // Plan Today is answered first
        save_window_geometry();
        // Close to tray (zero background rendering!) when enabled, unless explicitly quitting
        if (!quitting_ && !qa_mode_ && settings_.close_to_tray) {
            hide_to_tray();
            return 0;
        }
        if (!quitting_ && !qa_mode_) {
            request_quit();
            return 0;
        }
        quitting_ = true;
        DestroyWindow(hwnd_);
        return 0;
    case WM_ENDSESSION:
        if (wp) { // Windows ends every program now: nothing to reopen
            watcher_.stop();
            flush_dirty_state(/*finalize_open_intervals=*/true);
        }
        return 0;
    case WM_EXITSIZEMOVE:
        save_window_geometry();
        return 0;
    case kMsgTrayIcon:
        if (LOWORD(lp) == WM_LBUTTONUP || LOWORD(lp) == WM_LBUTTONDBLCLK) {
            restore_from_tray();
        } else if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) {
            show_tray_menu();
        }
        return 0;
    case kMsgActivityChg:
        if (!qa_mode_) sample_activity_and_guard(/*from_win_event=*/true);
        return 0;
    case kMsgGeminiResult:
        process_completed_gemini_results();
        return 0;
    case kMsgBrowserAct:
        process_browser_actions();
        return 0;
    case WM_SIZE:
        if (wp == SIZE_MINIMIZED) {
            animating_ = false;
            return 0;
        }
        if (!in_tray_ && LOWORD(lp) > 0 && HIWORD(lp) > 0) {
            resize_swapchain(LOWORD(lp), HIWORD(lp));
            render(true);
        }
        return 0;
    case WM_DPICHANGED: {
        dpi_ = static_cast<float>(HIWORD(wp));
        if (dc_) dc_->SetDpi(dpi_, dpi_);
        text_cache_.clear();
        backdrop_bmp_.Reset();
        modal_page_bmp_.Reset();
        modal_page_key_.valid = false;
        cal_month_bmp_.Reset();
        cal_month_key_.valid = false;
        const auto* suggested = reinterpret_cast<const RECT*>(lp);
        SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top,
                     suggested->right - suggested->left, suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        request_redraw();
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
        mmi->ptMinTrackSize.x = 720;
        mmi->ptMinTrackSize.y = 520;
        return 0;
    }
    case WM_POWERBROADCAST:
        if (wp == PBT_APMSUSPEND) {
            if (!qa_mode_) flush_dirty_state(/*finalize_open_intervals=*/true);
            return TRUE;
        }
        if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND) {
            if (!qa_mode_) on_one_second_tick(); // it finds the gap, whether or not Windows told of the sleep
            refresh_sightline();
            request_redraw();
            return TRUE;
        }
        return DefWindowProcW(hwnd_, msg, wp, lp);
    case WM_TIMECHANGE: // also another time zone
        _tzset();
        reload_cache();
        return 0;
    case WM_WTSSESSION_CHANGE:
        if (wp == WTS_SESSION_UNLOCK) {
            auto evs = sched_.fire_anchor_event(TriggerType::PcUnlock, now_epoch());
            if (!evs.empty()) dispatch_reminders(evs);
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd_, &ps);
        if (!in_tray_) render(true);
        EndPaint(hwnd_, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_SETCURSOR:
        // A calendar block's lower edge resizes it
        if (LOWORD(lp) == HTCLIENT && (cal_cursor_ns_ || cal_drag_.mode == CalDragMode::Resize)) {
            SetCursor(LoadCursorW(nullptr, IDC_SIZENS));
            return TRUE;
        }
        if (LOWORD(lp) == HTCLIENT) {
            POINT pt{};
            if (GetCursorPos(&pt) && ScreenToClient(hwnd_, &pt)) {
                const float scale = 96.0f / dpi_;
                if (dragging_text_ || over_text_field(static_cast<float>(pt.x) * scale, static_cast<float>(pt.y) * scale)) {
                    SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
                    return TRUE;
                }
            }
        }
        return DefWindowProcW(hwnd_, msg, wp, lp);
    case WM_MOUSEMOVE: {
        if (!tracking_mouse_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
            TrackMouseEvent(&tme);
            tracking_mouse_ = true;
        }
        const float scale = 96.0f / dpi_;
        on_mouse_move(static_cast<float>(GET_X_LPARAM(lp)) * scale,
                      static_cast<float>(GET_Y_LPARAM(lp)) * scale);
        return 0;
    }
    case WM_MOUSELEAVE:
        tracking_mouse_ = false;
        on_mouse_leave();
        return 0;
    case WM_LBUTTONDOWN: {
        const float scale = 96.0f / dpi_;
        SetCapture(hwnd_);
        on_mouse_down(static_cast<float>(GET_X_LPARAM(lp)) * scale,
                      static_cast<float>(GET_Y_LPARAM(lp)) * scale);
        return 0;
    }
    case WM_LBUTTONUP: {
        if (GetCapture() == hwnd_) ReleaseCapture();
        const float scale = 96.0f / dpi_;
        on_mouse_up(static_cast<float>(GET_X_LPARAM(lp)) * scale,
                    static_cast<float>(GET_Y_LPARAM(lp)) * scale);
        return 0;
    }
    case WM_MOUSEWHEEL:
        on_mouse_wheel(GET_WHEEL_DELTA_WPARAM(wp));
        return 0;
    case WM_KEYDOWN:
        on_key_down(wp);
        return 0;
    case WM_CHAR:
        on_char(static_cast<wchar_t>(wp));
        return 0;
    case WM_TIMER:
        if (wp == kTimerSecId) {
            on_one_second_tick();
            return 0;
        }
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd_, kTimerSecId);
        remove_tray_icon();
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd_, msg, wp, lp);
    }
}

} // namespace lucent::win
