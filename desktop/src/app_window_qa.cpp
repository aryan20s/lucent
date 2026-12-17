#include "app_window_internal.hpp"

#include <dwmapi.h>

#include <filesystem>
#include <fstream>

namespace lucent::win {

using namespace lucent::ui::theme;
using namespace lucent::win::detail;
bool AppWindow::run_gpu_benchmark(const std::wstring& out_file) {
    qa_mode_ = true;
    gemini_key_available_ = false;
    sightline_.set_visible(false);
    SetWindowPos(hwnd_, HWND_TOPMOST, 40, 40, 1060, 700, SWP_SHOWWINDOW);
    if (!ensure_gpu_resources()) return false;

    // Warmup 30 frames
    for (int i = 0; i < 30; ++i) render(/*uncapped_present=*/true);
    if (d3d_ctx_) d3d_ctx_->Flush();

    auto bench_scene = [&](const char* label, NavPage p, ModalKind m, int frames) -> std::pair<double, double> {
        page_ = p;
        modal_ = m;
        page_anim_ = 1.0f;
        modal_anim_ = (m != ModalKind::None) ? 1.0f : 0.0f;
        nav_pill_y_ = 64.0f + static_cast<int>(p) * 40.0f;
        render(true);
        if (d3d_ctx_) d3d_ctx_->Flush();

        const int64_t t0 = qpc_now();
        for (int i = 0; i < frames; ++i) {
            // Vary nav_pill_y slightly so each frame executes real dynamic draw work
            nav_pill_y_ = 64.0f + static_cast<int>(p) * 40.0f + std::sin(static_cast<float>(i) * 0.05f) * 0.25f;
            render(/*uncapped_present=*/true);
        }
        if (d3d_ctx_) d3d_ctx_->Flush();
        const int64_t t1 = qpc_now();
        const double sec = std::max(0.0001, static_cast<double>(t1 - t0) / static_cast<double>(qpc_freq_));
        const double fps = static_cast<double>(frames) / sec;
        const double ms = (sec * 1000.0) / static_cast<double>(frames);
        (void)label;
        return {fps, ms};
    };

    auto r_today = bench_scene("Today", NavPage::Today, ModalKind::None, 500);
    auto r_stats = bench_scene("Stats (30-key heatmap)", NavPage::Stats, ModalKind::None, 500);
    auto r_modal = bench_scene("New Block Modal", NavPage::Schedule, ModalKind::NewBlock, 500);

    // Maximized window benchmark (full monitor resolution!)
    ShowWindow(hwnd_, SW_SHOWMAXIMIZED);
    RECT mrc{};
    GetClientRect(hwnd_, &mrc);
    const UINT mw_px = static_cast<UINT>(std::max<LONG>(1, mrc.right - mrc.left));
    const UINT mh_px = static_cast<UINT>(std::max<LONG>(1, mrc.bottom - mrc.top));
    resize_swapchain(mw_px, mh_px);
    for (int i = 0; i < 20; ++i) render(true);
    auto r_max_today = bench_scene("Maximized Today", NavPage::Today, ModalKind::None, 500);
    auto r_max_stats = bench_scene("Maximized Stats", NavPage::Stats, ModalKind::None, 500);
    auto r_max_modal = bench_scene("Maximized Modal", NavPage::Schedule, ModalKind::NewBlock, 500);

    // Also verify tray hide releases GPU swapchain cleanly
    hide_to_tray();
    const bool tray_released_gpu = (swapchain_ == nullptr && dc_ == nullptr && in_tray_);
    restore_from_tray();
    const bool restored_ok = ensure_gpu_resources() && !in_tray_;

    std::ofstream ofs{std::filesystem::path(out_file)};
    if (ofs) {
        ofs << "allow_tearing=" << (allow_tearing_ ? "true" : "false") << "\n"
            << "normal_1060x700_today_fps=" << r_today.first << " (" << r_today.second << " ms/frame)\n"
            << "normal_1060x700_stats_fps=" << r_stats.first << " (" << r_stats.second << " ms/frame)\n"
            << "normal_1060x700_modal_fps=" << r_modal.first << " (" << r_modal.second << " ms/frame)\n"
            << "maximized_res=" << mw_px << "x" << mh_px << "\n"
            << "maximized_today_fps=" << r_max_today.first << " (" << r_max_today.second << " ms/frame)\n"
            << "maximized_stats_fps=" << r_max_stats.first << " (" << r_max_stats.second << " ms/frame)\n"
            << "maximized_modal_fps=" << r_max_modal.first << " (" << r_max_modal.second << " ms/frame)\n"
            << "tray_gpu_released=" << (tray_released_gpu ? "true" : "false") << "\n"
            << "tray_restored_ok=" << (restored_ok ? "true" : "false") << "\n";
    }

    quitting_ = true;
    DestroyWindow(hwnd_);
    return true;
}

bool AppWindow::save_window_bmp(const std::wstring& path) {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int w = std::max<int>(1, rc.right - rc.left);
    const int h = std::max<int>(1, rc.bottom - rc.top);

    HDC hdc_win = GetDC(hwnd_);
    HDC hdc_mem = CreateCompatibleDC(hdc_win);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 24;
    bi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP hbm = CreateDIBSection(hdc_mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!hbm || !bits) {
        if (hbm) DeleteObject(hbm);
        DeleteDC(hdc_mem);
        ReleaseDC(hwnd_, hdc_win);
        return false;
    }
    HGDIOBJ old = SelectObject(hdc_mem, hbm);

    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    DwmFlush();
    Sleep(35);
    POINT origin{0, 0};
    ClientToScreen(hwnd_, &origin);
    HDC hdc_screen = GetDC(nullptr);
    BitBlt(hdc_mem, 0, 0, w, h, hdc_screen, origin.x, origin.y, SRCCOPY | CAPTUREBLT);
    ReleaseDC(nullptr, hdc_screen);

    const int stride = ((w * 3 + 3) & ~3);
    const uint32_t img_sz = static_cast<uint32_t>(stride * h);
    BITMAPFILEHEADER fh{};
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    fh.bfSize = fh.bfOffBits + img_sz;

    std::ofstream ofs(std::filesystem::path(path), std::ios::binary);
    bool ok = false;
    if (ofs) {
        ofs.write(reinterpret_cast<const char*>(&fh), sizeof(fh));
        ofs.write(reinterpret_cast<const char*>(&bi.bmiHeader), sizeof(bi.bmiHeader));
        ofs.write(reinterpret_cast<const char*>(bits), img_sz);
        ok = static_cast<bool>(ofs);
    }

    SelectObject(hdc_mem, old);
    DeleteObject(hbm);
    DeleteDC(hdc_mem);
    ReleaseDC(hwnd_, hdc_win);
    return ok;
}

bool AppWindow::run_visual_qa(const std::wstring& out_dir) {
    qa_mode_ = true;
    gemini_key_available_ = false;
    sightline_.set_visible(false);
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(out_dir), ec);

    auto settle_and_snap = [&](const std::wstring& name, bool reset_scroll = true) {
        page_anim_ = 1.0f;
        modal_anim_ = (modal_ != ModalKind::None) ? 1.0f : 0.0f;
        tune_modal_anim_ = tune_open_modal_ ? 1.0f : 0.0f;
        nav_pill_y_ = 64.0f + static_cast<int>(page_) * 40.0f;
        if (reset_scroll) {
            scroll_y_ = 0.0f;
            scroll_target_ = 0.0f;
        }
        for (int i = 0; i < 4; ++i) {
            render(true);
            Sleep(15);
        }
        save_window_bmp(out_dir + L"\\" + name + L".bmp");
    };

    auto resize_win = [&](int w, int h) {
        SetWindowPos(hwnd_, HWND_TOPMOST, 40, 40, w, h, SWP_SHOWWINDOW);
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        resize_swapchain(static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left)),
                         static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top)));
    };

    resize_win(1060, 700);
    page_ = NavPage::Today; modal_ = ModalKind::None;
    settle_and_snap(L"01_today_empty");
    page_ = NavPage::Schedule; settle_and_snap(L"02_schedule_empty");
    page_ = NavPage::Shelves; settle_and_snap(L"03_shelves_empty");
    page_ = NavPage::Stats; settle_and_snap(L"04_stats_normal");
    page_ = NavPage::Guard; settle_and_snap(L"05_guard_empty");
    page_ = NavPage::Settings; settle_and_snap(L"06_settings_normal");

    // Modals (NewBlock at normal + hover checklist + scrolled Tune + small window, NewQuota, CalibrateMouse, ConfirmClearData)
    page_ = NavPage::Today;
    open_modal(ModalKind::NewBlock);
    settle_and_snap(L"07_modal_newblock");
    strict_help_pinned_ = true;
    settle_and_snap(L"07b_modal_strict_hover");
    strict_help_pinned_ = false;
    tune_open_modal_ = true;
    tune_modal_anim_ = 1.0f;
    render(true);
    modal_scroll_y_ = std::max(0.0f, modal_content_h_ - modal_viewport_h_);
    modal_scroll_target_ = modal_scroll_y_;
    settle_and_snap(L"07c_modal_tune_scrolled");
    tune_open_modal_ = false;
    tune_modal_anim_ = 0.0f;
    modal_scroll_y_ = 0.0f;
    modal_scroll_target_ = 0.0f;
    resize_win(740, 540);
    settle_and_snap(L"08_modal_small");
    resize_win(1060, 700);
    page_ = NavPage::Guard;
    open_modal(ModalKind::NewQuota);
    settle_and_snap(L"08b_modal_newquota");
    page_ = NavPage::Today;
    open_modal(ModalKind::CalibrateMouse);
    settle_and_snap(L"09_calibrate_mouse");
    open_modal(ModalKind::ConfirmClearData);
    settle_and_snap(L"10_confirm_delete");
    close_modal();

    // Populate representative QA data ONLY inside isolated :memory: QA DB to inspect populated list/card layouts
    {
        TaskBlock qa_t1{};
        qa_t1.id = "qa_t1"; qa_t1.start_time = "14:00"; qa_t1.end_time = "14:45"; qa_t1.duration_minutes = 45;
        qa_t1.title = "Study Physics, Ch.4 Dynamics"; qa_t1.tiny_action = "Write Problem 1 variables";
        qa_t1.launch_target = "https://ocw.mit.edu"; qa_t1.bucket = LifeBucket::Work; qa_t1.strictness = Strictness::L2_Focused;
        qa_t1.repeat_days_mask = 0x3Eu; // Weekdays
        qa_t1.allowed_apps = "code.exe, obsidian.exe";
        qa_t1.pad = settings_.default_pad;
        db_.upsert_task(qa_t1);

        TaskBlock qa_t2{};
        qa_t2.id = "qa_t2"; qa_t2.start_time = "18:00"; qa_t2.end_time = "18:30"; qa_t2.duration_minutes = 30;
        qa_t2.title = "Sketch Practice"; qa_t2.tiny_action = "Draw 1 cube";
        qa_t2.bucket = LifeBucket::Hobby; qa_t2.strictness = Strictness::L1_Gentle; qa_t2.pad = settings_.default_pad;
        db_.upsert_task(qa_t2);

        HabitTrigger qa_h{};
        qa_h.id = "qa_h1"; qa_h.title = "Desk Stretch & Water"; qa_h.tiny_action = "Stand up for 2 minutes";
        qa_h.trigger_type = TriggerType::AfterBlock; qa_h.trigger_spec = "After Block"; qa_h.pad = settings_.default_pad;
        db_.upsert_habit(qa_h);

        ShelfItem qa_s{};
        qa_s.id = "qa_s1"; qa_s.kind = ShelfKind::ToWatch; qa_s.title = "Frieren"; qa_s.est_minutes = 24;
        qa_s.progress_cursor = "Ep 12"; qa_s.tiny_action = "Watch first 5 min"; qa_s.launch_target = "https://crunchyroll.com";
        db_.upsert_shelf_item(qa_s);

        ServiceGroup qa_g{};
        qa_g.id = "qa_g1"; qa_g.name = "Short-Form Video"; qa_g.links_summary = "youtube.com/shorts, tiktok.com";
        qa_g.daily_limit_sec = 900; qa_g.reset_hour_local = 4;
        db_.upsert_service_group(qa_g);

        ServiceGroup qa_g0{};
        qa_g0.id = "qa_g0";
        qa_g0.name = "X / Twitter";
        qa_g0.links_summary = "x.com, twitter.com";
        qa_g0.daily_limit_sec = 0; // 0 min = always blocked
        db_.upsert_service_group(qa_g0);

        const int64_t tnow = now_epoch();
        const std::string qday = SqliteStore::compute_day_bucket(tnow, settings_.daily_reset_hour);
        db_.add_usage_span(UsageSpan{"qa_sp1", "qa_g1", "windows-pc", qday, tnow - 720, tnow - 120, false}); // 10m used

        std::vector<ActivityEvent> qa_evs{
            ActivityEvent{0, qday, tnow - 7200, tnow - 4200, "Code.exe", "app_window_pages.cpp - Visual Studio Code", "", "", "Work", LifeBucket::Work, false},
            ActivityEvent{0, qday, tnow - 4200, tnow - 3000, "chrome.exe", "MIT OCW Classical Mechanics - Google Chrome", "ocw.mit.edu", "https://ocw.mit.edu/courses", "Work", LifeBucket::Work, false},
            ActivityEvent{0, qday, tnow - 3000, tnow - 2400, "AFK", "Away from keyboard", "", "", "AFK", LifeBucket::Rest, true},
            ActivityEvent{0, qday, tnow - 2400, tnow - 1200, "blender.exe", "donut_pt4.blend - Blender", "", "", "Hobby", LifeBucket::Hobby, false},
            ActivityEvent{0, qday, tnow - 1200, tnow - 600, "chrome.exe", "Home / X - Google Chrome", "x.com", "https://x.com/home", "Mindless Drift", LifeBucket::Fun, false},
            ActivityEvent{0, qday, tnow - 600, tnow - 120, "Discord.exe", "#general - Discord", "", "", "Communication", LifeBucket::Work, false}
        };
        db_.insert_activity_events_bulk(qa_evs);

        // Seed realistic non-consecutive sessions, milestones & hobby/fun activity across 20 days ONLY in :memory: QA DB
        // (intentionally includes open rest days on d=2, d=8, d=14 to verify resilient 17-of-20 consistency!)
        for (int d = 0; d < 20; ++d) {
            if (d == 2 || d == 8 || d == 14) continue; // Open rest days!
            const int64_t ts = tnow - static_cast<int64_t>(d) * 86400;
            const std::string db_day = SqliteStore::compute_day_bucket(ts, settings_.daily_reset_hour);
            if (d == 5) {
                // Light day (partial effort below full baseline)
                db_.add_session_log(SessionLog{0, db_day, ts - 1200, ts - 720, 480, "Quick Notes Review",
                                               LifeBucket::Work, Strictness::L1_Gentle, false, false, "block", false});
                continue;
            }
            db_.add_session_log(SessionLog{0, db_day, ts - 3600, ts - 900, 2700 - (d % 4) * 300,
                                           d == 0 ? "Study Physics, Ch.4 Dynamics" : "Deep Focus Sprint",
                                           LifeBucket::Work, Strictness::L2_Focused, false, true, "block", false});
            if (d == 0 || d == 3 || d == 6) {
                // 5-min start that extended into flow!
                db_.add_session_log(SessionLog{0, db_day, ts - 1500, ts - 300, 1200, "Sketch Practice",
                                               LifeBucket::Hobby, Strictness::L1_Gentle, true, true, "block", true});
            }
            if (d == 1 || d == 4) {
                // Hobby + Fun activity on prior days so stacked momentum shows all 3 chosen buckets
                db_.insert_activity_events_bulk({
                    ActivityEvent{0, db_day, ts - 5400, ts - 3000, "blender.exe", "donut.blend - Blender", "", "", "Hobby", LifeBucket::Hobby, false},
                    ActivityEvent{0, db_day, ts - 2400, ts - 1200, "chrome.exe", "Frieren - Crunchyroll", "crunchyroll.com", "https://crunchyroll.com", "Fun", LifeBucket::Fun, false}
                });
            }
            if (d < 7) {
                db_.add_milestone_event(MilestoneEvent{0, db_day, ts - 600, "habit_done", "Desk Stretch & Water", "After Block"});
            }
        }
        // Prior 7-day drift for calm drift-reduction comparison
        {
            const int64_t prev_ts = tnow - 9 * 86400;
            const std::string prev_day = SqliteStore::compute_day_bucket(prev_ts, settings_.daily_reset_hour);
            db_.insert_activity_events_bulk({
                ActivityEvent{0, prev_day, prev_ts - 3600, prev_ts - 1200, "chrome.exe", "Home / X", "x.com", "https://x.com", "Mindless Drift", LifeBucket::Fun, false}
            });
        }
        db_.add_milestone_event(MilestoneEvent{0, qday, tnow - 500, "shelf_progress", "Frieren", "Ep 13"});
        db_.add_milestone_event(MilestoneEvent{0, qday, tnow - 400, "off_duty", "Off-Duty Mode", ""});
        db_.upsert_category_rule(CategoryRule{"qa_cr1", "Discord.exe", "exe", "Fun", LifeBucket::Fun, 50});
        db_.reclassify_activity_events(db_.list_category_rules());

        sched_.start_task("qa_t1", false, tnow);
        reload_cache();
    }
    page_ = NavPage::Today; settle_and_snap(L"11_today_active");
    page_ = NavPage::Schedule; settle_and_snap(L"12_schedule_populated");
    page_ = NavPage::Shelves; shelf_tab_ = 1; settle_and_snap(L"13_shelves_populated"); shelf_tab_ = 0;
    page_ = NavPage::Guard;
    in_guard_test_ = L"x.com";
    run_guard_rule_tester();
    settle_and_snap(L"14_guard_populated");
    in_guard_test_.clear(); guard_test_result_.clear();

    if (!services_.empty()) {
        open_edit_quota(services_.front());
        settle_and_snap(L"14b_modal_edit_quota");
        close_modal();
    }
    if (!tasks_.empty()) {
        page_ = NavPage::Schedule;
        open_edit_task(tasks_.front());
        settle_and_snap(L"12b_modal_edit_block");
        // A browser in Allowed apps is rejected inline (pages are judged one by one instead)
        if (comp_strict_ != Strictness::L1_Gentle) {
            in_block_allowed_ = L"zen.exe";
            modal_submit_attempted_ = true;
            render(true); // measure the form, then scroll to the inline message at its end
            modal_scroll_y_ = modal_scroll_target_ = std::max(0.0f, modal_content_h_ - modal_viewport_h_);
            settle_and_snap(L"12c_modal_edit_block_browser_allowed");
            modal_scroll_y_ = modal_scroll_target_ = 0.0f;
            modal_submit_attempted_ = false;
        }
        close_modal();
    }

    // Capture the real 8x downscale + 4px Gaussian (~32px) blurred Guard Shield over the app window!
    {
        page_ = NavPage::Guard;
        render(true);
        DwmFlush();
        Sleep(80);
        const auto snap_overlay = [&](const wchar_t* name) {
            DwmFlush();
            Sleep(80);
            if (HWND gh = guard_overlay_.hwnd()) {
                RECT gr{};
                GetWindowRect(gh, &gr);
                const int gw = std::max<int>(1, gr.right - gr.left);
                const int gh_h = std::max<int>(1, gr.bottom - gr.top);
                HDC hscr = GetDC(nullptr);
                HDC hmem = CreateCompatibleDC(hscr);
                BITMAPINFO bi{};
                bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                bi.bmiHeader.biWidth = gw;
                bi.bmiHeader.biHeight = -gh_h;
                bi.bmiHeader.biPlanes = 1;
                bi.bmiHeader.biBitCount = 24;
                bi.bmiHeader.biCompression = BI_RGB;
                void* bits = nullptr;
                HBITMAP hbm = CreateDIBSection(hmem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
                if (hbm && bits) {
                    HGDIOBJ old = SelectObject(hmem, hbm);
                    BitBlt(hmem, 0, 0, gw, gh_h, hscr, gr.left, gr.top, SRCCOPY | CAPTUREBLT);
                    const int stride = ((gw * 3 + 3) & ~3);
                    const uint32_t img_sz = static_cast<uint32_t>(stride * gh_h);
                    BITMAPFILEHEADER fh{};
                    fh.bfType = 0x4D42;
                    fh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
                    fh.bfSize = fh.bfOffBits + img_sz;
                    std::ofstream ofs{std::filesystem::path(out_dir + L"\\" + name + L".bmp"), std::ios::binary};
                    if (ofs) {
                        ofs.write(reinterpret_cast<const char*>(&fh), sizeof(fh));
                        ofs.write(reinterpret_cast<const char*>(&bi.bmiHeader), sizeof(bi.bmiHeader));
                        ofs.write(reinterpret_cast<const char*>(bits), img_sz);
                    }
                    SelectObject(hmem, old);
                    DeleteObject(hbm);
                }
                DeleteDC(hmem);
                ReleaseDC(nullptr, hscr);
            }
            guard_overlay_.dismiss(/*immediate=*/true);
        };

        GuardShieldEvent gsev{};
        gsev.blocked_hwnd = hwnd_;
        gsev.app_exe = "Discord.exe";
        gsev.target_label = "Discord";
        gsev.badge_label = "Blocked";
        gsev.reason = "Discord is blocked (0 min limit)";
        gsev.allow_once_enabled = false;
        gsev.appeal_enabled = true;
        gsev.audio_muted = true;
        guard_overlay_.show_shield(gsev, /*immediate_anim=*/true);
        snap_overlay(L"14c_guard_blur_overlay");

        // Tier 3 unreachable during a Focused block: offline shield
        GuardShieldEvent oev = gsev;
        oev.badge_label = strictness_label(Strictness::L2_Focused);
        oev.reason = "Offline \xE2\x80\x94 blocked until Gemini is reachable";
        guard_overlay_.show_shield(oev, /*immediate_anim=*/true);
        snap_overlay(L"14e_guard_offline_overlay");

        // Uncertain Tier 3 result: blocked by default, appeal offered
        GuardShieldEvent uev = oev;
        uev.reason = "Unclear if this is on task (55%)";
        guard_overlay_.show_shield(uev, /*immediate_anim=*/true);
        snap_overlay(L"14f_guard_uncertain_overlay");

        // Capture Tier 4 Guard Appeal modal (desktop app scope)
        GuardShieldEvent aev{};
        aev.app_exe = "Discord.exe";
        aev.task_id = "qa_t1";
        aev.target_label = "Discord";
        aev.context_cluster = "Study Physics, Ch.4 Dynamics";
        aev.cache_target = "Discord.exe";
        open_guard_appeal_modal(aev);
        in_appeal_reason_ = L"Need study group voice channel for Problem 2";
        settle_and_snap(L"14d_modal_guard_appeal");
        close_modal();
    }

    page_ = NavPage::Stats; stats_mode_ = 0; stats_range_ = 1; // 7 Days Progress tab
    refresh_progress_summary();
    settle_and_snap(L"18a_stats_progress");

    scroll_y_ = 480.0f; scroll_target_ = 480.0f;
    settle_and_snap(L"18e_stats_progress_lower", /*reset_scroll=*/false);
    scroll_y_ = 0.0f; scroll_target_ = 0.0f;

    open_modal(ModalKind::ProgressGoals);
    settle_and_snap(L"18f_modal_progress_goals");
    close_modal();

    stats_mode_ = 1; stats_range_ = 0; // Today Activity tab
    refresh_activity_summary();
    settle_and_snap(L"18_stats_activity");

    scroll_y_ = 320.0f; scroll_target_ = 320.0f;
    settle_and_snap(L"18b_stats_activity_apps", /*reset_scroll=*/false);
    scroll_y_ = 0.0f; scroll_target_ = 0.0f;

    open_modal(ModalKind::CategoryRules);
    settle_and_snap(L"18c_modal_categories");
    close_modal();

    open_quick_categorize("Discord.exe", "exe", "Fun", LifeBucket::Fun);
    settle_and_snap(L"18d_modal_categorize");
    close_modal();

    ShowWindow(hwnd_, SW_SHOWMAXIMIZED);
    Sleep(260);
    RECT mrc{};
    GetClientRect(hwnd_, &mrc);
    resize_swapchain(static_cast<UINT>(std::max<LONG>(1, mrc.right - mrc.left)),
                     static_cast<UINT>(std::max<LONG>(1, mrc.bottom - mrc.top)));
    page_ = NavPage::Today; modal_ = ModalKind::None;
    settle_and_snap(L"15_today_maximized");

    // Capture Thermal Heatmaps (synthetic in isolated :memory: QA DB!) & Sightline Pill
    resize_win(1060, 700);
    page_ = NavPage::Stats;
    stats_mode_ = 2;
    auto add_qa_blob = [](std::array<float, SqliteStore::PersistedTelemetry::kHeatCells>& g, float cx, float cy, float rad, float amp) {
        constexpr int W = SqliteStore::PersistedTelemetry::kHeatW;
        constexpr int H = SqliteStore::PersistedTelemetry::kHeatH;
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                const float dx = (static_cast<float>(x) + 0.5f) / W - cx;
                const float dy = (static_cast<float>(y) + 0.5f) / H - cy;
                const float d2 = (dx * dx + dy * dy) / (rad * rad);
                g[static_cast<size_t>(y * W + x)] += amp * std::exp(-d2 * 2.2f);
            }
        }
    };
    add_qa_blob(telemetry_.move_grid, 0.55f, 0.56f, 0.10f, 180.0f);
    add_qa_blob(telemetry_.move_grid, 0.52f, 0.34f, 0.08f, 95.0f);
    add_qa_blob(telemetry_.move_grid, 0.42f, 0.46f, 0.16f, 45.0f);
    add_qa_blob(telemetry_.move_grid, 0.65f, 0.48f, 0.13f, 38.0f);
    add_qa_blob(telemetry_.move_grid, 0.03f, 0.05f, 0.04f, 140.0f);
    add_qa_blob(telemetry_.move_grid, 0.08f, 0.94f, 0.04f, 55.0f);
    move_heat_dirty_ = true;

    add_qa_blob(telemetry_.click_grid, 0.55f, 0.54f, 0.045f, 120.0f);
    add_qa_blob(telemetry_.click_grid, 0.96f, 0.04f, 0.035f, 95.0f);
    add_qa_blob(telemetry_.click_grid, 0.06f, 0.94f, 0.04f, 75.0f);
    add_qa_blob(telemetry_.click_grid, 0.28f, 0.12f, 0.045f, 60.0f);
    click_heat_dirty_ = true;

    telemetry_.key_heat[0] = 48; telemetry_.key_heat[2] = 92; telemetry_.key_heat[11] = 110;
    telemetry_.key_heat[13] = 84; telemetry_.key_heat[14] = 66; telemetry_.key_heat[29] = 140;
    stats_tab_ = 0;
    settle_and_snap(L"16a_heatmap_keyboard");
    stats_tab_ = 1;
    settle_and_snap(L"16_heatmap_move");
    stats_tab_ = 2;
    settle_and_snap(L"17_heatmap_clicks");
    stats_tab_ = 0;

    sightline_.update_content(L"Study Physics, Ch.4 Dynamics", L"45:00", true, true);
    sightline_.set_visible(true, /*immediate=*/true);
    DwmFlush();
    Sleep(80);
    if (HWND ph = sightline_.hwnd()) {
        RECT wr{};
        GetWindowRect(ph, &wr);
        const float psc = sightline_.dpi_scale();
        const D2D1_RECT_F pr_dip = sightline_.pill_rect_dip();
        const int crop_l = wr.left + static_cast<int>(std::floor(pr_dip.left * psc)) - 8;
        const int crop_t = wr.top + static_cast<int>(std::floor(pr_dip.top * psc)) - 8;
        const int pw = std::max<int>(1, static_cast<int>(std::ceil((pr_dip.right - pr_dip.left) * psc)) + 16);
        const int ph_h = std::max<int>(1, static_cast<int>(std::ceil((pr_dip.bottom - pr_dip.top) * psc)) + 16);
        HDC hscr = GetDC(nullptr);
        HDC hmem = CreateCompatibleDC(hscr);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = pw;
        bi.bmiHeader.biHeight = -ph_h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 24;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP hbm = CreateDIBSection(hmem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (hbm && bits) {
            HGDIOBJ old = SelectObject(hmem, hbm);
            BitBlt(hmem, 0, 0, pw, ph_h, hscr, crop_l, crop_t, SRCCOPY | CAPTUREBLT);
            const int stride = ((pw * 3 + 3) & ~3);
            const uint32_t img_sz = static_cast<uint32_t>(stride * ph_h);
            BITMAPFILEHEADER fh{};
            fh.bfType = 0x4D42;
            fh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
            fh.bfSize = fh.bfOffBits + img_sz;
            std::ofstream ofs{std::filesystem::path(out_dir + L"\\08_sightline_pill.bmp"), std::ios::binary};
            if (ofs) {
                ofs.write(reinterpret_cast<const char*>(&fh), sizeof(fh));
                ofs.write(reinterpret_cast<const char*>(&bi.bmiHeader), sizeof(bi.bmiHeader));
                ofs.write(reinterpret_cast<const char*>(bits), img_sz);
            }
            SelectObject(hmem, old);
            DeleteObject(hbm);
        }
        DeleteDC(hmem);
        ReleaseDC(nullptr, hscr);
    }
    sightline_.set_visible(false, /*immediate=*/true);

    // 11. Real Undismissable Reminder Overlay visual capture + physical-pixel click hit-test!
    {
        ReminderEvent qa_ev{};
        qa_ev.id = "qa_rem";
        qa_ev.title = "Study Physics, Ch.4 Dynamics";
        qa_ev.tiny_action = "Write Problem 1 variables";
        qa_ev.launch_target = "https://ocw.mit.edu";
        qa_ev.strictness = Strictness::L1_Gentle;
        qa_ev.bucket = LifeBucket::Work;
        qa_ev.duration_minutes = 25;
        qa_ev.trigger_reason = "Missed 10 min ago (15:00)";
        qa_ev.pad = settings_.default_pad;

        reminder_win_.show_reminder(qa_ev, /*fullscreen_breakthrough=*/false, /*immediate_anim=*/true);
        DwmFlush();
        Sleep(100);

        bool no_overlap = true;
        bool click_just5m_ok = false;
        const float rscale = reminder_win_.dpi_scale();
        const auto rects = reminder_win_.button_rects_dip();
        for (size_t i = 0; i < rects.size(); ++i) {
            for (size_t j = i + 1; j < rects.size(); ++j) {
                const bool ov = (rects[i].left < rects[j].right && rects[i].right > rects[j].left &&
                                 rects[i].top < rects[j].bottom && rects[i].bottom > rects[j].top);
                if (ov) no_overlap = false;
            }
        }

        if (HWND rh = reminder_win_.hwnd()) {
            RECT rr{};
            GetWindowRect(rh, &rr);
            const D2D1_RECT_F pr_dip = reminder_win_.panel_rect_dip();
            const int crop_l = rr.left + static_cast<int>(std::floor(pr_dip.left * rscale)) - 10;
            const int crop_t = rr.top + static_cast<int>(std::floor(pr_dip.top * rscale)) - 10;
            const int rw = std::max<int>(1, static_cast<int>(std::ceil((pr_dip.right - pr_dip.left) * rscale)) + 20);
            const int rh_h = std::max<int>(1, static_cast<int>(std::ceil((pr_dip.bottom - pr_dip.top) * rscale)) + 20);
            HDC hscr = GetDC(nullptr);
            HDC hmem = CreateCompatibleDC(hscr);
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = rw;
            bi.bmiHeader.biHeight = -rh_h;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 24;
            bi.bmiHeader.biCompression = BI_RGB;
            void* bits = nullptr;
            HBITMAP hbm = CreateDIBSection(hmem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (hbm && bits) {
                HGDIOBJ old = SelectObject(hmem, hbm);
                BitBlt(hmem, 0, 0, rw, rh_h, hscr, crop_l, crop_t, SRCCOPY | CAPTUREBLT);
                const int stride = ((rw * 3 + 3) & ~3);
                const uint32_t img_sz = static_cast<uint32_t>(stride * rh_h);
                BITMAPFILEHEADER fh{};
                fh.bfType = 0x4D42;
                fh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
                fh.bfSize = fh.bfOffBits + img_sz;
                std::ofstream ofs{std::filesystem::path(out_dir + L"\\11_reminder_overlay.bmp"), std::ios::binary};
                if (ofs) {
                    ofs.write(reinterpret_cast<const char*>(&fh), sizeof(fh));
                    ofs.write(reinterpret_cast<const char*>(&bi.bmiHeader), sizeof(bi.bmiHeader));
                    ofs.write(reinterpret_cast<const char*>(bits), img_sz);
                }
                SelectObject(hmem, old);
                DeleteObject(hbm);
            }
            DeleteDC(hmem);
            ReleaseDC(nullptr, hscr);

            // Actually simulate physical-pixel click on Button [2] ("Just 5 Min")!
            if (rects.size() >= 4) {
                const int px = static_cast<int>(std::round(((rects[2].left + rects[2].right) * 0.5f) * rscale));
                const int py = static_cast<int>(std::round(((rects[2].top + rects[2].bottom) * 0.5f) * rscale));
                const LPARAM lpt = MAKELPARAM(px, py);
                SendMessageW(rh, WM_MOUSEMOVE, 0, lpt);
                SendMessageW(rh, WM_LBUTTONDOWN, MK_LBUTTON, lpt);
                SendMessageW(rh, WM_LBUTTONUP, 0, lpt);
                click_just5m_ok = (!reminder_win_.is_visible() && sched_.session().active && sched_.session().tiny_mode);
            }
        }
        reminder_win_.hide_reminder();

        std::ofstream rep{std::filesystem::path(out_dir + L"\\qa_reminder_check.txt")};
        if (rep) {
            rep << "dpi_scale=" << rscale << "\n"
                << "button_count=" << rects.size() << "\n"
                << "buttons_non_overlapping=" << (no_overlap ? "true" : "false") << "\n"
                << "click_just5m_ok=" << (click_just5m_ok ? "true" : "false") << "\n";
        }
    }

    quitting_ = true;
    DestroyWindow(hwnd_);
    return true;
}

} // namespace lucent::win
