#include "app_window_internal.hpp"
#include "lucent/text_util.hpp"
#include "gemini_winhttp.hpp"
#include "lucent/gemini_client.hpp"

#include <dwmapi.h>
#include <windowsx.h>
#include <wtsapi32.h>

#include <cstring>
#include <fstream>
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

    const std::string db_path = use_memory_db ? std::string(":memory:") : PlatformWin::default_db_path();
    db_.open(db_path, /*seed_if_empty=*/false);
    settings_ = db_.load_settings();
    sched_.set_reset_hour(settings_.daily_reset_hour);
    const std::string day_b = sched_.day_bucket(now_epoch());
    telemetry_ = db_.load_telemetry(day_b);
    guard_cache_.load_from_store(db_);
    refresh_gemini_key_status();
    sched_.sync_from_store(now_epoch());
    reload_cache();

    comp_pad_ = settings_.default_pad;
    comp_pad_.seed = PadSynth::random_seed();
    buttons_.reserve(64);
    sliders_.reserve(12);
    fields_.reserve(12);
    key_rects_.reserve(30);
}

AppWindow::~AppWindow() {
    try {
        if (ai_alive_) ai_alive_->store(false);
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
    shelves_ = db_.list_shelf_items();
    services_ = db_.list_service_groups();
    category_rules_ = db_.list_category_rules();
    exits_ = db_.list_emergency_exits(10);
    refresh_service_usage_cache();
    refresh_activity_summary();
    refresh_progress_summary();
    sync_browser_guard_policy();
    refresh_sightline();
    request_redraw();
}

void AppWindow::refresh_service_usage_cache() {
    service_used_sec_.clear();
    service_counted_.clear();
    service_subtitle_w_.clear();
    if (!db_.is_open()) return;
    const std::string day_b = sched_.day_bucket(now_epoch());
    for (const auto& g : services_) {
        service_used_sec_[g.id] = db_.compute_used_seconds(g.id, day_b);
    }
    // Why today's time counted: seconds per service, rule kind, app and matched text
    service_counted_ = rule_match::counted(db_.list_usage_spans({day_b}));
    for (const auto& g : services_) {
        const auto ct = service_counted_.find(g.id);
        const std::string sub = rule_match::row_subtitle(
            g, ct != service_counted_.end() ? &ct->second : nullptr, 2,
            [](int64_t s) { return PlatformWin::to_utf8(format_duration_hm(s)); });
        service_subtitle_w_[g.id] = to_wide(sub);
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
    const std::string filter = PlatformWin::to_utf8(in_activity_filter_);
    auto events = db_.list_activity_events(buckets, filter);

    const ActivityEvent* live_ptr = activity_tracker_.current_event();
    if (live_ptr && !filter.empty()) {
        const std::string fl = text::to_lower_ascii(filter);
        const bool match = text::to_lower_ascii(live_ptr->app_exe).find(fl) != std::string::npos ||
                           text::to_lower_ascii(live_ptr->window_title).find(fl) != std::string::npos ||
                           text::to_lower_ascii(live_ptr->domain).find(fl) != std::string::npos ||
                           text::to_lower_ascii(live_ptr->category).find(fl) != std::string::npos;
        if (!match) live_ptr = nullptr;
    }
    activity_summary_ = ActivityTracker::summarize(events, live_ptr, 12);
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
    const auto acts = db_.list_activity_events(query_buckets);
    const auto milestones = db_.list_milestone_events(query_buckets);
    const auto spans = db_.list_usage_spans(query_buckets);
    const int64_t active_elapsed = (sched_.session().active && sched_.session().elapsed_seconds > 0)
        ? sched_.session().elapsed_seconds
        : 0;
    progress_summary_ = ActivityTracker::compute_progress(
        now_s, settings_.daily_reset_hour, opts, sessions, acts, milestones, services_, spans,
        activity_tracker_.current_event(), active_elapsed);
}

void AppWindow::reclassify_and_refresh() {
    category_rules_ = db_.list_category_rules();
    const int updated = db_.reclassify_activity_events(category_rules_);
    if (auto* cur = activity_tracker_.current_event_mut(); cur && !cur->is_afk) {
        const auto cls = ActivityTracker::classify(cur->app_exe, cur->window_title, cur->domain, cur->url, false, category_rules_);
        cur->category = cls.category;
        cur->bucket = cls.bucket;
    }
    refresh_activity_summary();
    refresh_progress_summary();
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
    if (!hwnd_ || qa_mode_ || in_tray_ || !db_.is_open()) return;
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
    case NavPage::Guard:    prefix = L"Guard"; break;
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
    const SightlineStatus st = sched_.compute_sightline_status(now_epoch(), settings_.off_duty, 300);
    const bool want = settings_.sightline_enabled && !qa_mode_ && st.should_show;
    if (want) {
        sightline_.update_content(to_wide(st.title), to_wide(st.timing), st.is_active, st.is_running);
    }
    sightline_.set_visible(want);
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
    if (in_tray_) return;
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
    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
    last_qpc_ = qpc_now();
    request_redraw();
}

void AppWindow::show_tray_menu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, kCmdTrayOpen, L"Open Lucent");
    AppendMenuW(menu, MF_STRING, kCmdTrayQuick,
                sched_.session().active ? (sched_.session().running ? L"Pause Active Block" : L"Resume Active Block")
                                        : L"Start 25-Minute Focus");
    AppendMenuW(menu, MF_STRING | (settings_.sightline_enabled ? MF_CHECKED : 0), kCmdTraySight, L"Show Corner Sightline");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdTrayQuit, L"Quit Lucent");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    const UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);

    if (cmd == kCmdTrayOpen) {
        restore_from_tray();
    } else if (cmd == kCmdTrayQuick) {
        if (sched_.session().active) {
            if (sched_.session().running) sched_.pause();
            else sched_.resume();
        } else {
            sched_.start_ad_hoc("Focus Session", "Work on one small step", "", LifeBucket::Work,
                                Strictness::L1_Gentle, 25, settings_.default_pad, false, now_epoch());
        }
        refresh_sightline();
        if (!in_tray_) request_redraw();
    } else if (cmd == kCmdTraySight) {
        settings_.sightline_enabled = !settings_.sightline_enabled;
        persist_settings();
    } else if (cmd == kCmdTrayQuit) {
        quitting_ = true;
        DestroyWindow(hwnd_);
    }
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
    COLORREF cap = RGB(9, 18, 34);
    DwmSetWindowAttribute(hwnd_, 35, &cap, sizeof(cap));

    wts_registered_ = WTSRegisterSessionNotification(hwnd_, NOTIFY_FOR_THIS_SESSION) != FALSE;

    // Start zero-hook, zero-cursor-lag Raw Input telemetry with calibrated physical CPI!
    win_tel_.set_mouse_cpi(settings_.mouse_cpi);
    if (telemetry_enabled_) {
        win_tel_.start(hInstance);
    }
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

    guard_overlay_.create(hInstance, d2d_factory_.Get(), dwrite_.Get(),
                          [this](const GuardShieldEvent& ev, GuardShieldAction act) {
                              handle_guard_shield_action(ev, act);
                          });

    if (settings_.close_to_tray) {
        init_tray_icon();
    }
    SetTimer(hwnd_, kTimerSecId, 1000, nullptr);

    const int show_cmd = (nCmdShow == SW_SHOWNORMAL && settings_.win_maximized && !qa_mode_) ? SW_SHOWMAXIMIZED : nCmdShow;
    ShowWindow(hwnd_, show_cmd);
    UpdateWindow(hwnd_);
    update_window_title();
    request_redraw();

    // Startup catch-up: fire recent missed reminders (<= 60m, e.g. opened at 15:10 for 15:00)
    // and roll older misses (> 60m or yesterday) calmly into Carryover without popup spam.
    if (!qa_mode_) {
        const auto missed = sched_.collect_missed_reminders(now_epoch(), 3600);
        if (!missed.fire_now.empty()) {
            dispatch_reminders(missed.fire_now);
        } else if (!missed.stale_carryover_titles.empty()) {
            const size_t n_miss = missed.stale_carryover_titles.size();
            show_toast(std::to_wstring(n_miss) + (n_miss == 1 ? L" earlier block moved to carryover" : L" earlier blocks moved to carryover"));
        }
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
            const uint64_t phase = GetTickCount64() / 500ULL;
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
    if (!animations_enabled()) nav_pill_y_ = 64.0f + static_cast<int>(page_) * 40.0f;
    scroll_y_ = 0.0f;
    scroll_target_ = 0.0f;
    focused_field_ = TextFieldId::None;
    field_all_selected_ = false;
    animating_ = animations_enabled();
    if (page_ == NavPage::Stats) {
        if (stats_mode_ == 0) refresh_progress_summary();
        else if (stats_mode_ == 1) refresh_activity_summary();
    } else if (page_ == NavPage::Guard) {
        refresh_service_usage_cache();
        refresh_gemini_key_status();
    }
    update_window_title();
    request_redraw();
}

void AppWindow::open_modal(ModalKind m, bool keep_edit_state) {
    if (!keep_edit_state) {
        editing_id_.clear();
        if (m == ModalKind::NewBlock || m == ModalKind::NewHabit) {
            in_block_title_.clear();
            in_block_time_ = L"19:00";
            in_block_tiny_.clear();
            in_block_launch_.clear();
            set_rule_fields({});
            comp_bucket_ = 0;
            comp_dur_min_ = 25;
            comp_dur_custom_ = false;
            in_block_dur_ = L"25";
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
            comp_shelf_kind_ = shelf_tab_;
            in_shelf_title_.clear();
            in_shelf_tiny_.clear();
            in_shelf_launch_.clear();
            in_shelf_progress_ = (shelf_tab_ == 1) ? L"Ep 1" : L"";
        } else if (m == ModalKind::NewQuota) {
            in_quota_name_.clear();
            set_rule_fields({});
            in_quota_mins_ = L"15";
            comp_quota_checkin_min_ = 0;
        } else if (m == ModalKind::EditCategoryRule) {
            set_rule_fields({});
            in_cat_name_ = L"Work";
            comp_cat_bucket_ = 0;
        } else if (m == ModalKind::ProgressGoals) {
            comp_goal_window_ = settings_.consistency_window_days;
            comp_goal_target_pct_ = settings_.consistency_target_pct;
            comp_goal_baseline_min_ = settings_.daily_baseline_minutes;
        }
    }
    // Popovers belong to what was in front before the dialog
    cal_qa_.open = false;
    cal_scope_ = CalScope{};
    cal_drag_ = CalDrag{};
    mm_.open = false;
    comp_hint_key_.valid = false;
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
    field_all_selected_ = false;
    reveal_focus_ = false;
    suggest_ = AppSuggest{};
    rules_key_.clear();
    rules_preview_ = MatchPreview{};
    rules_problem_ = RulesProblem{};
    // The preview and the suggested apps come from activity read once here (a block's, with More options)
    rule_activity_loaded_ = false;
    rule_windows_.clear();
    rule_apps_.clear();
    if (m == ModalKind::NewQuota || m == ModalKind::EditCategoryRule || (m == ModalKind::NewBlock && comp_more_open_)) load_rule_activity();
    focused_btn_hash_ = 0;
    footer_btn_hashes_.clear();
    if (m == ModalKind::NewBlock || m == ModalKind::NewHabit) focused_field_ = TextFieldId::BlockTitle;
    else if (m == ModalKind::NewShelfItem) focused_field_ = TextFieldId::ShelfTitle;
    else if (m == ModalKind::NewQuota) focused_field_ = TextFieldId::QuotaName;
    else if (m == ModalKind::EditCategoryRule) focused_field_ = shown_rule_fields().front();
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
    in_block_time_ = to_wide(t.start_time.empty() ? "19:00" : t.start_time);
    in_block_tiny_ = to_wide(t.tiny_action);
    in_block_launch_ = to_wide(t.launch_target);
    set_rule_fields(t.allowed);
    comp_bucket_ = std::clamp(static_cast<int>(t.bucket), 0, 2);
    comp_dur_min_ = std::clamp(t.duration_minutes, 5, 480);
    comp_dur_custom_ = !(comp_dur_min_ == 15 || comp_dur_min_ == 25 || comp_dur_min_ == 45 || comp_dur_min_ == 60);
    in_block_dur_ = std::to_wstring(comp_dur_min_);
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
    in_block_tiny_ = to_wide(h.tiny_action);
    in_block_launch_ = to_wide(h.launch_target);
    comp_bucket_ = std::clamp(static_cast<int>(h.bucket), 0, 2);
    comp_habit_trigger_ = h.trigger_type;
    comp_pad_ = PadSynth::sanitized(h.pad);
    open_modal(ModalKind::NewHabit, /*keep_edit_state=*/true);
}

void AppWindow::open_edit_shelf(const ShelfItem& s) {
    editing_id_ = s.id;
    comp_shelf_kind_ = std::clamp(static_cast<int>(s.kind), 0, 3);
    in_shelf_title_ = to_wide(s.title);
    in_shelf_tiny_ = to_wide(s.tiny_action);
    in_shelf_launch_ = to_wide(s.launch_target);
    in_shelf_progress_ = to_wide(s.progress_cursor);
    open_modal(ModalKind::NewShelfItem, /*keep_edit_state=*/true);
}

void AppWindow::open_edit_quota(const ServiceGroup& g) {
    editing_id_ = g.id;
    in_quota_name_ = to_wide(g.name);
    set_rule_fields(g.rules);
    in_quota_mins_ = std::to_wstring(std::max(0, g.daily_limit_sec / 60));
    comp_quota_checkin_min_ = std::max(0, g.checkin_every_sec / 60);
    open_modal(ModalKind::NewQuota, /*keep_edit_state=*/true);
}

void AppWindow::open_edit_category_rule(const CategoryRule& r) {
    editing_id_ = r.id;
    set_rule_fields(r.rules);
    in_cat_name_ = to_wide(r.category.empty() ? "Work" : r.category);
    if (r.category == "Mindless Drift") comp_cat_bucket_ = 3;
    else if (r.bucket == LifeBucket::Hobby) comp_cat_bucket_ = 1;
    else if (r.bucket == LifeBucket::Fun) comp_cat_bucket_ = 2;
    else comp_cat_bucket_ = 0;

    open_modal(ModalKind::EditCategoryRule, /*keep_edit_state=*/true);
}

void AppWindow::open_quick_categorize(const std::string& label, bool is_site,
                                      const std::string& current_cat, LifeBucket current_bucket) {
    // An app or site that already has a rule of its own opens that rule
    for (const auto& r : category_rules_) {
        if (rule_match::names_activity(r.rules, label, is_site)) {
            open_edit_category_rule(r);
            return;
        }
    }
    CategoryRule fresh{};
    fresh.rules = rule_match::rules_for_activity(label, is_site);
    fresh.category = (current_cat.empty() || current_cat == "Uncategorized") ? "Work" : current_cat;
    fresh.bucket = current_bucket;
    open_edit_category_rule(fresh);
}

void AppWindow::close_modal() {
    win_tel_.stop_calibration();
    editing_id_.clear();
    modal_submit_attempted_ = false;
    if (modal_ == ModalKind::EditCategoryRule && return_to_categories_modal_) {
        return_to_categories_modal_ = false;
        open_modal(ModalKind::CategoryRules);
        return;
    }
    return_to_categories_modal_ = false;
    mm_.open = false;
    suggest_ = AppSuggest{};
    rule_windows_.clear();
    rule_apps_.clear();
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
    field_all_selected_ = false;
    request_redraw();
}

void AppWindow::on_one_second_tick() {
    const int64_t now_s = now_epoch();

    // 1. Drain zero-hook Raw Input telemetry (RAM-only atomics; zero SQLite writes here!)
    if (telemetry_enabled_) {
        win_tel_.refresh_cached_state();
        const std::string today_b = sched_.day_bucket(now_s);
        if (telemetry_.day_bucket != today_b) {
            telemetry_.day_bucket = today_b;
            telemetry_.mouse_meters_today = 0.0;
            telemetry_.keystrokes_today = 0;
            telemetry_.clicks_today = 0;
            telemetry_.focus_seconds_today = 0;
            telemetry_dirty_ = true;
            refresh_service_usage_cache();
        }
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
            for (size_t i = 0; i < 30; ++i) {
                telemetry_.key_heat[i] += d.key_buckets[i];
            }
            telemetry_dirty_ = true;
        }
        if (sched_.session().active && sched_.session().running) {
            ++telemetry_.focus_seconds_today;
            telemetry_dirty_ = true;
        }
    }

    // 2. Phase 4 & 5: Sample active window / browser domain / AFK + Service Quota spans + Guard Shield
    if (!qa_mode_) {
        sample_activity_and_guard(/*from_win_event=*/false);
        sync_browser_guard_policy();
    }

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
    auto res = sched_.tick(1, now_s);
    if (res.soft_block_ended) {
        play_pad_preview(sched_.session().pad);
        restore_from_tray();
        open_modal(ModalKind::SoftBlockEnd);
    }
    if (!res.fired_reminders.empty()) {
        dispatch_reminders(res.fired_reminders);
    }

    // 5. Event-Anchored Habit Trigger: Returning from >15m idle
    const uint32_t idle = PlatformWin::idle_seconds();
    if (prev_idle_sec_ >= 900 && idle < 10) {
        auto evs = sched_.fire_anchor_event(TriggerType::IdleReturn15m, now_s);
        if (!evs.empty()) dispatch_reminders(evs);
    }
    prev_idle_sec_ = idle;

    refresh_sightline();
    // Only redraw if visible AND a live readout (Today timer, Stats, or Guard) changed!
    if (!in_tray_ && (page_ == NavPage::Today || page_ == NavPage::Stats || page_ == NavPage::Guard)) {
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

void AppWindow::sample_activity_and_guard(bool from_win_event) {
    const int64_t now_s = now_epoch();
    const std::string day_b = sched_.day_bucket(now_s);

    // If user is currently interacting with our own Guard Shield overlay, leave it undisturbed!
    const HWND cur_fg = GetForegroundWindow();
    if (guard_overlay_.is_visible() && cur_fg && cur_fg == guard_overlay_.hwnd()) {
        // Keep retrying an offline block's Tier 3 check so the shield lifts once Gemini is reachable
        if (offline_shield_active_ && settings_.guard_enforcement_enabled && gemini_key_available_) {
            const std::string dod = !sched_.session().definition_of_done.empty()
                ? sched_.session().definition_of_done
                : sched_.session().tiny_action;
            dispatch_async_gemini_check(GuardEngine::session_context_cluster(sched_.session()), dod,
                                        offline_shield_target_, /*update_tester_ui=*/false);
        }
        return;
    }

    // Offline blocks belong to the running focus block only
    if (!sched_.session().active && !offline_blocked_.empty()) {
        offline_blocked_.clear();
    }

    live_snap_ = activity_watcher_.capture_snapshot(now_s, settings_.afk_threshold_sec);
    live_fg_.exe_name = live_snap_.app_exe;
    live_fg_.window_title = live_snap_.window_title;

    // A. Phase 4 ActivityWatch-grade coalesced event tracking (0 SQLite writes while in same window)
    if (settings_.activity_tracking_enabled) {
        ActivitySample sample{};
        sample.now_epoch_s = now_s;
        sample.day_bucket = day_b;
        sample.app_exe = live_snap_.app_exe;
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
    GuardTarget tgt{};
    tgt.app_exe = live_snap_.app_exe;
    tgt.window_title = live_snap_.window_title;
    tgt.domain = live_snap_.domain;
    tgt.url = live_snap_.url;

    const auto matched_svc = live_snap_.is_afk ? std::nullopt : GuardEngine::find_matching_service(services_, tgt);
    const ServiceGroup* svc = matched_svc ? &matched_svc->service : nullptr;
    live_match_ = matched_svc;

    // Build effective used-seconds map (cached DB seconds + unflushed live RAM delta)
    std::unordered_map<std::string, int64_t> eff_used = service_used_sec_;
    if (svc) {
        eff_used[svc->id] += guard_engine_.open_span_extra_seconds(svc->id, day_b);
    }

    const bool util_open = (utility_unlock_until_epoch_ > now_s);
    const GuardDecision dec = live_snap_.is_afk
        ? GuardDecision{}
        : GuardEngine::evaluate(tgt, sched_.session(), services_, eff_used, category_rules_, guard_cache_, util_open,
                                &offline_blocked_);

    const bool exempt_span = (dec.source == "task-whitelist") ||
                             (svc && svc->exempt_when_on_task &&
                              dec.verdict == GuardVerdict::Allow &&
                              (dec.source == "cache" || dec.source == "hydrogen"));
    // Usage check-in: at each mark the service's timer pauses until the check-in is answered
    int checkin_mark = 0;
    if (settings_.guard_enforcement_enabled && svc && !exempt_span &&
        dec.verdict == GuardVerdict::Allow && dec.source == "quota") {
        checkin_mark = checkins_.due(*svc, dec.quota_used_sec, day_b);
    }
    set_pending_checkin(checkin_mark > 0 ? svc->id : std::string(), checkin_mark);

    auto finished_span = guard_engine_.tick_usage_span(
        now_s, day_b, "windows-pc", checkin_mark > 0 ? std::nullopt : matched_svc, live_snap_.app_exe,
        live_snap_.is_afk, exempt_span);
    if (finished_span.has_value()) {
        db_.add_usage_span(*finished_span);
        refresh_service_usage_cache();
    }

    // Trigger optional async Gemini Decision-2 check for ambiguous targets during Focused/Lockdown blocks
    if (settings_.guard_enforcement_enabled && dec.needs_ai_check && gemini_key_available_ && !live_snap_.is_afk) {
        const std::string ctx = GuardEngine::session_context_cluster(sched_.session());
        const std::string dod = !sched_.session().definition_of_done.empty()
            ? sched_.session().definition_of_done
            : sched_.session().tiny_action;
        dispatch_async_gemini_check(ctx, dod, tgt, /*update_tester_ui=*/false);
    }

    // Browser tab-level delegation: when the Lucent browser extension is active, it shows blocks and
    // check-ins ONLY in the tab, so other tabs stay usable. Only when the extension is reporting the
    // very tab in the focused window; on pages it can't see (non-http, stale), the native shield
    // covers the window instead.
    const bool browser_handled_by_ext =
        ActivityTracker::is_browser_exe(live_snap_.app_exe) &&
        live_snap_.browser_ext_active &&
        activity_watcher_.browser_extension_seen_recently(now_s);

    if (checkin_mark > 0) {
        if (browser_handled_by_ext) {
            if (guard_overlay_.is_visible()) guard_overlay_.dismiss();
        } else if (guard_overlay_.showing_checkin()) {
            // Back on the paused app: the check-in stays in front until it is answered
            guard_overlay_.bring_to_front();
        } else if (live_snap_.fg_hwnd && live_snap_.fg_hwnd != hwnd_ && !reminder_win_.is_visible()) {
            if (guard_overlay_.is_visible()) guard_overlay_.dismiss(/*immediate=*/true);
            GuardShieldEvent cev{};
            cev.blocked_hwnd = live_snap_.fg_hwnd;
            cev.app_exe = live_snap_.app_exe;
            cev.domain = live_snap_.domain;
            cev.url = live_snap_.url;
            cev.window_title = live_snap_.window_title;
            cev.target_label = svc->name;
            cev.prompt = GuardEngine::checkin_prompt(*svc, dec.quota_used_sec);
            cev.service_id = svc->id;
            cev.checkin_mark = checkin_mark;
            guard_overlay_.show_shield(cev);
        }
    } else if (!settings_.guard_enforcement_enabled || live_snap_.is_afk || dec.verdict != GuardVerdict::Block) {
        // Switched to an allowed window (or AFK / Guard disabled): dismiss any active blur overlay cleanly.
        // An unanswered check-in comes back when its app does.
        if (guard_overlay_.is_visible()) {
            guard_overlay_.dismiss();
        }
        offline_shield_active_ = false;
        last_shielded_hwnd_ = nullptr;
        if (!live_snap_.is_afk && !live_snap_.app_exe.empty() && audio_muter_.is_muted_by_us(live_snap_.app_exe)) {
            audio_muter_.unmute_app(live_snap_.app_exe);
        }
    } else if (!reminder_win_.is_visible()) {
        // A check-in left over another window gives way to the block
        if (guard_overlay_.showing_checkin()) guard_overlay_.dismiss(/*immediate=*/true);
        if (browser_handled_by_ext) {
            if (guard_overlay_.is_visible()) guard_overlay_.dismiss();
        } else if (live_snap_.fg_hwnd && live_snap_.fg_hwnd != hwnd_ && !guard_overlay_.is_visible()) {
            const std::string shield_key = live_snap_.app_exe + "|" + live_snap_.domain + "|" + dec.source;
            const bool cooldown_ok = (live_snap_.fg_hwnd != last_shielded_hwnd_) ||
                                     (shield_key != last_shield_key_) ||
                                     (now_s - last_shield_epoch_s_ >= 10);
            if (cooldown_ok) {
                last_shielded_hwnd_ = live_snap_.fg_hwnd;
                last_shield_key_ = shield_key;
                last_shield_epoch_s_ = now_s;

                // Mute the blocked app's Windows Core Audio sessions
                DWORD blocked_pid = 0;
                GetWindowThreadProcessId(live_snap_.fg_hwnd, &blocked_pid);
                const int newly_muted = audio_muter_.mute_app(blocked_pid, live_snap_.app_exe);
                const bool muted_now = (newly_muted > 0) || audio_muter_.is_muted_by_us(live_snap_.app_exe);

                // Show 8x downscaled + 4px Gaussian (~32px) blurred overlay directly over the blocked window
                // with the Guard Shield dialog floating above it!
                GuardShieldEvent sev{};
                sev.blocked_hwnd = live_snap_.fg_hwnd;
                sev.app_exe = live_snap_.app_exe;
                sev.domain = live_snap_.domain;
                sev.url = live_snap_.url;
                sev.window_title = live_snap_.window_title;
                sev.task_id = sched_.session().task_id;
                sev.target_label = !dec.matched_service_name.empty()
                    ? dec.matched_service_name
                    : (!live_snap_.domain.empty() ? live_snap_.domain : live_snap_.app_exe);
                sev.prompt = GuardEngine::block_prompt(dec, sev.target_label, sched_.session(),
                                                       svc ? svc->checkin_every_sec : 0,
                                                       muted_now ? "Sound is muted." : "");
                sev.context_cluster = GuardEngine::session_context_cluster(sched_.session());
                // Same enriched key evaluate() reads, so an approved appeal's pin actually lifts the block
                sev.cache_target = !dec.cache_target.empty()
                    ? dec.cache_target
                    : GuardEngine::build_cache_target(GuardEngine::enrich_target(tgt));
                sev.allow_once_enabled = false;
                sev.appeal_enabled = true;
                sev.audio_muted = muted_now;
                offline_shield_active_ = (dec.source == "offline");
                offline_shield_key_ = DecisionCache::normalize_key(sev.context_cluster, sev.cache_target);
                offline_shield_target_ = tgt;
                guard_overlay_.show_shield(sev);
            }
        }
    }

    if (from_win_event && !in_tray_ && (page_ == NavPage::Guard || (page_ == NavPage::Stats && stats_mode_ <= 1))) {
        request_redraw();
    }
}

void AppWindow::sync_browser_guard_policy() {
    const int64_t now_s = now_epoch();
    const std::string day_b = sched_.day_bucket(now_s);

    BrowserGuardPolicy pol{};
    pol.enforcement_enabled = settings_.guard_enforcement_enabled;
    pol.utility_unlocked = (utility_unlock_until_epoch_ > now_s);
    pol.session = sched_.session();
    pol.services = services_;
    pol.used_sec_by_service = service_used_sec_;
    for (const auto& g : services_) {
        pol.used_sec_by_service[g.id] += guard_engine_.open_span_extra_seconds(g.id, day_b);
    }
    pol.category_rules = category_rules_;
    pol.cache_entries = guard_cache_.list_entries(256);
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
            ev.context_cluster = a.context.empty() ? GuardEngine::session_context_cluster(sched_.session()) : a.context;
            ev.cache_target = a.cache_target;
            ev.task_id = a.task_id.empty() ? sched_.session().task_id : a.task_id;
            open_guard_appeal_modal(ev);
        } else if (a.action == "allow_once" && !a.cache_target.empty()) {
            GuardEntry pin{};
            pin.context_cluster = a.context.empty() ? "general" : a.context;
            pin.target = a.cache_target;
            pin.verdict = GuardVerdict::Allow;
            pin.confidence = 1.0f;
            pin.source = "cache";
            pin.category = "on_task_override";
            pin.pinned = true;
            guard_cache_.put(pin, &db_);
            sync_browser_guard_policy();
            show_toast(L"Allowed tab for this focus block");
        } else if (a.action == "emergency_exit") {
            restore_from_tray();
            open_modal(ModalKind::EmergencyExit);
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
        GuardEntry pin{};
        pin.context_cluster = ev.context_cluster;
        pin.target = ev.cache_target;
        pin.verdict = GuardVerdict::Allow;
        pin.confidence = 1.0f;
        pin.source = "cache";
        pin.category = "on_task_override";
        pin.pinned = true;
        guard_cache_.put(pin, &db_);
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

bool AppWindow::promote_desktop_app_to_task_whitelist(const std::string& task_id, const std::string& app_exe) {
    if (task_id.empty() || app_exe.empty() || ActivityTracker::is_browser_exe(app_exe) || app_exe == "browser") {
        return false;
    }
    if (!db_.add_task_allowed_app(task_id, app_exe)) return false;
    if (auto updated = db_.get_task(task_id)) {
        if (sched_.session().active && sched_.session().task_id == task_id) {
            sched_.session().allowed = updated->allowed;
        }
    }
    tasks_ = db_.list_tasks();
    sync_browser_guard_policy();
    return true;
}

void AppWindow::open_guard_appeal_modal(const GuardShieldEvent& ev) {
    appeal_event_ = ev;
    in_appeal_reason_.clear();
    appeal_pending_ = false;
    appeal_feedback_.clear();
    appeal_feedback_ok_ = false;
    restore_from_tray();
    open_modal(ModalKind::GuardAppeal);
}

void AppWindow::submit_guard_appeal() {
    if (appeal_pending_) return;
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
    const std::string ctx = ev.context_cluster.empty() ? GuardEngine::session_context_cluster(sched_.session()) : ev.context_cluster;
    const std::string dod = !sched_.session().definition_of_done.empty()
        ? sched_.session().definition_of_done
        : sched_.session().tiny_action;
    const std::string target_desc = !ev.url.empty()
        ? (ev.url + (ev.window_title.empty() ? "" : (" (" + ev.window_title + ")")))
        : (!ev.domain.empty() ? (ev.domain + " - " + ev.window_title) : (ev.app_exe + " - " + ev.window_title));
    const std::string rebuttal = "Target: " + target_desc + ". User reason: " + reason;

    HWND target_hwnd = hwnd_;
    auto alive = ai_alive_;

    std::thread([this, alive, target_hwnd, ev, ctx, dod, rebuttal]() {
        const std::string h_req = GeminiClient::build_hydrogen_appeal_request(ctx, dod, rebuttal, 0.50f);
        auto h_resp = GeminiWinHttp::post_json(GeminiClient::hydrogen_endpoint(), h_req);
        PendingAppealResult out{};
        out.event = ev;
        if (h_resp.has_value()) {
            out.network_ok = true;
            const auto vr = GeminiClient::parse_verification_response(*h_resp, true);
            out.passed = vr.passed;
            out.reasoning = vr.reasoning;
        }
        if (!alive->load()) return;
        {
            std::lock_guard<std::mutex> lock(ai_mu_);
            ai_appeals_.push_back(std::move(out));
        }
        PostMessageW(target_hwnd, kMsgGeminiResult, 0, 0);
    }).detach();
}

void AppWindow::dispatch_async_gemini_check(const std::string& ctx, const std::string& dod,
                                            const GuardTarget& tgt, bool update_tester_ui) {
    if (qa_mode_ || !gemini_key_available_ || !hwnd_) return;
    // Key on the enriched target, exactly as GuardEngine::evaluate() looks it up
    const GuardTarget etgt = GuardEngine::enrich_target(tgt);
    const std::string target_key = GuardEngine::build_cache_target(etgt);
    if (target_key.empty()) return; // nothing identifiable to judge
    const std::string norm = DecisionCache::normalize_key(ctx, target_key);
    const int64_t now_s = now_epoch();

    {
        std::lock_guard<std::mutex> lock(ai_mu_);
        if (auto it = ai_inflight_.find(norm); it != ai_inflight_.end() && (now_s - it->second) < 30) {
            return;
        }
        ai_inflight_[norm] = now_s;
    }

    // Describe the page as the user sees it (cleaned title, no browser name), not the raw window
    const std::string url_or_app = !etgt.url.empty() ? etgt.url : (!etgt.domain.empty() ? etgt.domain : etgt.app_exe);
    const std::string title = etgt.window_title;
    const std::string active_task_id = sched_.session().task_id;
    HWND target_hwnd = hwnd_;
    auto alive = ai_alive_;

    std::thread([this, alive, target_hwnd, ctx, dod, tgt, active_task_id, url_or_app, title, target_key, norm, update_tester_ui]() {
        const std::string req_json = GeminiClient::build_guard_decision_request(ctx, dod, url_or_app, title);
        auto resp = GeminiWinHttp::post_json(GeminiClient::decisions_endpoint(), req_json);
        if (resp.has_value() && GeminiClient::is_valid_decision_response(*resp)) {
            // Uncertain results (< 0.70) block by default; Tier 4 runs only if the user appeals
            const GuardEntry ge = GuardEngine::resolve_tier3_entry(
                GeminiClient::parse_guard_decision_response(ctx, target_key, *resp));
            if (!alive->load()) return;
            std::lock_guard<std::mutex> lock(ai_mu_);
            ai_inflight_.erase(norm);
            ai_completed_.push_back(PendingGeminiResult{ge, tgt, active_task_id, norm, update_tester_ui});
            PostMessageW(target_hwnd, kMsgGeminiResult, 0, 0);
        } else {
            // Any failure (no network, timeout, HTTP error, bad key) blocks the target in memory.
            // The in-flight timestamp stays, so the next retry waits out the 30 s throttle.
            if (!alive->load()) return;
            std::lock_guard<std::mutex> lock(ai_mu_);
            ai_failed_.push_back(PendingGeminiFailure{norm, update_tester_ui});
            PostMessageW(target_hwnd, kMsgGeminiResult, 0, 0);
        }
    }).detach();
}

void AppWindow::dispatch_async_hydrogen_exit_reflection(int64_t exit_row_id,
                                                        const std::string& task_title,
                                                        const std::string& justification,
                                                        const std::vector<EmergencyExitRecord>& prior_exits) {
    if (qa_mode_ || !gemini_key_available_ || !hwnd_ || exit_row_id <= 0 || prior_exits.empty()) return;
    HWND target_hwnd = hwnd_;
    auto alive = ai_alive_;

    std::thread([this, alive, target_hwnd, exit_row_id, task_title, justification, prior_exits]() {
        const std::string req_json = GeminiClient::build_hydrogen_exit_request(task_title, justification, prior_exits);
        auto resp = GeminiWinHttp::post_json(GeminiClient::hydrogen_endpoint(), req_json);
        if (!resp.has_value() || !alive->load()) return;
        const std::string reflection = GeminiClient::parse_hydrogen_text(*resp);
        if (reflection.empty() || !alive->load()) return;
        {
            std::lock_guard<std::mutex> lock(ai_mu_);
            ai_exit_reflections_.push_back(PendingExitReflection{exit_row_id, reflection});
        }
        PostMessageW(target_hwnd, kMsgGeminiResult, 0, 0);
    }).detach();
}

void AppWindow::process_completed_gemini_results() {
    std::deque<PendingGeminiResult> batch;
    std::deque<PendingExitReflection> reflections;
    std::deque<PendingAppealResult> appeals;
    std::deque<PendingGeminiFailure> failures;
    {
        std::lock_guard<std::mutex> lock(ai_mu_);
        batch.swap(ai_completed_);
        reflections.swap(ai_exit_reflections_);
        appeals.swap(ai_appeals_);
        failures.swap(ai_failed_);
    }
    if (!failures.empty()) {
        // Tier 3 unreachable: block these targets in memory only (never written to the DecisionCache)
        for (const auto& f : failures) {
            if (sched_.session().active) {
                offline_blocked_.insert(f.norm_key);
            }
            if (f.update_tester_ui) {
                guard_test_allowed_ = false;
                guard_test_result_ = L"Offline \u2014 blocked until Gemini is reachable";
                request_redraw();
            }
        }
        sync_browser_guard_policy();
    }
    if (!batch.empty()) {
        for (const auto& item : batch) {
            guard_cache_.put(item.entry, &db_);
            // Gemini reachable again: the real verdict replaces any offline block
            offline_blocked_.erase(item.norm_key);
            if (offline_shield_active_ && item.norm_key == offline_shield_key_) {
                offline_shield_active_ = false;
                if (item.entry.verdict == GuardVerdict::Allow && guard_overlay_.is_visible()) {
                    guard_overlay_.dismiss();
                    last_shielded_hwnd_ = nullptr;
                    if (!item.target.app_exe.empty()) {
                        audio_muter_.unmute_app(item.target.app_exe);
                    }
                }
            }
            if (item.update_tester_ui) {
                guard_test_allowed_ = (item.entry.verdict == GuardVerdict::Allow);
                guard_test_result_ = to_wide(
                    std::string(guard_test_allowed_ ? "Allowed by " : "Blocked by ") +
                    item.entry.source + " (" + std::to_string(static_cast<int>(item.entry.confidence * 100.0f)) + "%)");
                request_redraw();
            }
        }
        sync_browser_guard_policy();
    }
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

            // Tier 4 approved!
            const auto& ev = res.event;
            GuardTarget tgt{};
            tgt.app_exe = ev.app_exe;
            tgt.domain = ev.domain;
            tgt.url = ev.url;
            tgt.window_title = ev.window_title;

            const bool is_web = GuardEngine::is_web_target(tgt);
            bool whitelisted_app = false;
            if (!is_web && !ev.task_id.empty() && !ev.app_exe.empty()) {
                whitelisted_app = promote_desktop_app_to_task_whitelist(ev.task_id, ev.app_exe);
            }

            // Always persist exact target/page in SQLite DecisionCache (for websites, ONLY this exact URL/page/title!)
            if (!ev.cache_target.empty()) {
                GuardEntry pin{};
                pin.context_cluster = ev.context_cluster.empty() ? "general" : ev.context_cluster;
                pin.target = ev.cache_target;
                pin.verdict = GuardVerdict::Allow;
                pin.confidence = 0.94f;
                pin.source = "hydrogen";
                pin.category = "on_task_override";
                pin.pinned = true;
                guard_cache_.put(pin, &db_);
            }

            if (!ev.app_exe.empty() && ev.app_exe != "browser") {
                audio_muter_.unmute_app(ev.app_exe);
            }
            if (guard_overlay_.is_visible()) {
                guard_overlay_.dismiss();
            }
            sync_browser_guard_policy();
            if (modal_ == ModalKind::GuardAppeal) {
                close_modal();
            }
            if (ev.blocked_hwnd && IsWindow(ev.blocked_hwnd)) {
                ShowWindowAsync(ev.blocked_hwnd, SW_RESTORE);
                SetForegroundWindow(ev.blocked_hwnd);
            }
            if (whitelisted_app) {
                show_toast(L"Approved — added " + to_wide(ev.app_exe) + L" to task whitelist");
            } else {
                show_toast(L"Appeal approved for this page");
            }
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

void AppWindow::import_activitywatch_file() {
    const std::wstring path = PlatformWin::browse_open_json_dialog(hwnd_);
    if (path.empty()) return;
    std::ifstream ifs(PlatformWin::to_utf8(path), std::ios::binary);
    if (!ifs) {
        show_toast(L"Could not open the selected file. Check file permissions and try again.");
        return;
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    auto events = ActivityTracker::import_activitywatch_json(ss.str(), settings_.daily_reset_hour, category_rules_);
    if (events.empty()) {
        show_toast(L"No ActivityWatch events found. Export a bucket JSON file and try again.");
        return;
    }
    const int n = db_.insert_activity_events_bulk(events);
    refresh_activity_summary();
    request_redraw();
    show_toast(L"Imported " + std::to_wstring(n) + L" activity events");
}

void AppWindow::export_activity_file() {
    bool is_csv = false;
    const std::wstring path = PlatformWin::browse_save_activity_dialog(hwnd_, is_csv);
    if (path.empty()) return;
    flush_dirty_state(/*finalize_open_intervals=*/false);
    std::vector<std::string> buckets;
    if (stats_range_ != 3) {
        const int days = (stats_range_ == 0) ? 1 : (stats_range_ == 1 ? 7 : 30);
        buckets = SqliteStore::compute_recent_day_buckets(now_epoch(), days, settings_.daily_reset_hour);
    }
    const auto events = db_.list_activity_events(buckets, PlatformWin::to_utf8(in_activity_filter_));
    const std::string data = is_csv ? ActivityTracker::export_csv(events) : ActivityTracker::export_json(events);
    std::ofstream ofs(PlatformWin::to_utf8(path), std::ios::binary);
    if (!ofs) {
        show_toast(L"Could not write the export file. Choose a writable folder and try again.");
        return;
    }
    ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
    show_toast(L"Exported " + std::to_wstring(events.size()) + (is_csv ? L" events (CSV)" : L" events (JSON)"));
}

bool AppWindow::step_animations(float dt) {
    bool active = false;
    const bool anim_on = animations_enabled();

    const float target_nav_y = 64.0f + static_cast<int>(page_) * 40.0f;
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
    if (settings_.off_duty) prog_target = 1.0f;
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
        pending_reminders_.push_back(ev);
    }
    if (!reminder_win_.is_visible()) {
        show_next_queued_reminder();
    }
}

void AppWindow::show_next_queued_reminder() {
    if (reminder_win_.is_visible()) return;
    while (!pending_reminders_.empty()) {
        ReminderEvent ev = pending_reminders_.front();
        pending_reminders_.pop_front();
        // Queued behind another reminder while the user started this block themselves
        if (!ev.is_habit && sched_.is_session_task(ev.source_id)) continue;
        reminder_win_.show_reminder(ev, settings_.fullscreen_breakthrough);
        return;
    }
}

void AppWindow::handle_reminder_action(const ReminderEvent& ev, ReminderAction act) {
    const int64_t now_s = now_epoch();
    if (act == ReminderAction::StartAndLaunch || act == ReminderAction::Just5Min) {
        const bool tiny = (act == ReminderAction::Just5Min);
        if (!ev.is_habit && !ev.source_id.empty() && db_.get_task(ev.source_id).has_value()) {
            sched_.start_task(ev.source_id, tiny, now_s);
        } else {
            sched_.start_ad_hoc(ev.title, ev.tiny_action, ev.launch_target, ev.bucket,
                                ev.strictness, ev.duration_minutes, ev.pad, tiny, now_s,
                                ev.is_habit ? "habit" : "ad_hoc",
                                ev.is_habit ? ev.trigger_reason : "");
        }
        settings_.off_duty = false;
        if (!ev.launch_target.empty() && !qa_mode_) PlatformWin::launch_target(ev.launch_target);
        reload_cache();
    } else if (act == ReminderAction::Reschedule15m) {
        if (!ev.is_habit && !ev.source_id.empty()) {
            db_.increment_task_snooze(ev.source_id);
            auto t = db_.get_task(ev.source_id);
            if (t.has_value()) {
                const int64_t at = now_s + 15 * 60;
                const std::string at_day = day_key(local_day_of(at));
                const std::string at_hhmm = hhmm_of(static_cast<int>((at - local_epoch_at(local_day_of(at), 0)) / 60));
                if (task_is_repeating(*t)) {
                    // Only today's start moves; the other days keep their usual time
                    if (const auto occ = sched_.occurrence_for_day(*t, now_s)) {
                        const std::string series = day_key(occ->series_day);
                        std::erase_if(t->exceptions, [&](const TaskException& x) { return x.series_day == series; });
                        t->exceptions.push_back({series, false, at_day, at_hhmm, occ->duration_min});
                    }
                } else {
                    t->start_date = at_day;
                    t->start_time = at_hhmm;
                    t->scheduled_epoch_s = 0;
                }
                db_.upsert_task(*t);
                if (t->snooze_count >= 2) {
                    restore_from_tray();
                    open_modal(ModalKind::BarrierTriage);
                }
            }
            reload_cache();
        }
    }
    show_next_queued_reminder();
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
        PostMessageW(hwnd_, WM_NULL, 0, 0);  // A sent message alone does not wake the idle loop
        return kActivateAccepted;
    }

    switch (msg) {
    case WM_CLOSE:
        save_window_geometry();
        // Close to tray (zero background rendering!) when enabled, unless explicitly quitting
        if (!quitting_ && !qa_mode_ && settings_.close_to_tray) {
            hide_to_tray();
            return 0;
        }
        quitting_ = true;
        DestroyWindow(hwnd_);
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
            suspend_tick_ms_ = GetTickCount64();
            flush_dirty_state(/*finalize_open_intervals=*/true);
            return TRUE;
        }
        if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND) {
            const uint64_t now_ms = GetTickCount64();
            const int64_t sleep_sec = (suspend_tick_ms_ > 0 && now_ms >= suspend_tick_ms_)
                ? static_cast<int64_t>((now_ms - suspend_tick_ms_) / 1000ULL)
                : 0;
            suspend_tick_ms_ = 0;
            const int64_t now_s = now_epoch();
            const std::string today_b = sched_.day_bucket(now_s);
            if (telemetry_.day_bucket != today_b) {
                // Crossed 04:00 AM reset while sleeping/hibernated -> reset Off-Duty cleanly
                settings_.off_duty = false;
                persist_settings();
            }
            const auto pres = sched_.handle_power_resume(sleep_sec, now_s);
            if (!pres.missed.fire_now.empty()) {
                dispatch_reminders(pres.missed.fire_now);
            } else if (pres.closed_stale_session) {
                show_toast(L"Previous session moved to carryover");
            } // a short sleep pauses the session, which the Today hero already shows (Paused)
            refresh_sightline();
            request_redraw();
            return TRUE;
        }
        return DefWindowProcW(hwnd_, msg, wp, lp);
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
