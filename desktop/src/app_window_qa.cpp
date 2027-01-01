#include "app_window_internal.hpp"
#include "qa_capture_win.hpp"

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
        nav_pill_y_ = ui::theme::kNavTop + static_cast<int>(p) * ui::theme::kNavStep;
        render(true);
        if (d3d_ctx_) d3d_ctx_->Flush();

        const int64_t t0 = qpc_now();
        for (int i = 0; i < frames; ++i) {
            // Vary nav_pill_y slightly so each frame executes real dynamic draw work
            nav_pill_y_ = ui::theme::kNavTop + static_cast<int>(p) * ui::theme::kNavStep + std::sin(static_cast<float>(i) * 0.05f) * 0.25f;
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
    auto r_stats = bench_scene("Stats (Progress)", NavPage::Stats, ModalKind::None, 500);
    auto r_modal = bench_scene("New Block Modal", NavPage::Schedule, ModalKind::NewBlock, 500);
    // A busy week in the calendar (benchmark :memory: DB only): repeating, one-off and overlapping blocks
    {
        const int64_t today = local_day_of(now_epoch());
        const char* titles[6] = {"Morning Review", "Deep Work", "Study Session", "Office Hours", "Practice", "Reading"};
        for (int i = 0; i < 6; ++i) {
            TaskBlock t{};
            t.id = "bench_" + std::to_string(i);
            t.title = titles[i];
            t.start_time = hhmm_of(8 * 60 + i * 110);
            t.duration_minutes = 25 + 15 * i;
            t.end_time = SchedulerEngine::compute_end_hhmm(t.start_time, t.duration_minutes);
            t.bucket = static_cast<LifeBucket>(i % 3);
            t.repeat = (i % 2 == 0) ? RepeatRule::weekly(0x3Eu) : RepeatRule{};
            t.start_date = day_key(today - (i % 2 == 0 ? 14 : -(i % 4)));
            t.pad = settings_.default_pad;
            db_.upsert_task(t);
        }
        reload_cache();
    }
    auto r_sched = bench_scene("Schedule Week", NavPage::Schedule, ModalKind::None, 500);
    cal_view_ = 2;
    auto r_sched_m = bench_scene("Schedule Month", NavPage::Schedule, ModalKind::None, 500);
    cal_view_ = 1;
    auto r_shelves = bench_scene("Shelves", NavPage::Shelves, ModalKind::None, 500);
    stats_mode_ = 1;
    auto r_stats_act = bench_scene("Stats Activity", NavPage::Stats, ModalKind::None, 500);
    stats_mode_ = 2; refresh_category_usage();
    auto r_stats_cat = bench_scene("Stats Categories", NavPage::Stats, ModalKind::None, 500);
    stats_mode_ = 3; stats_tab_ = 0;
    auto r_stats_keys = bench_scene("Stats Input Keys", NavPage::Stats, ModalKind::None, 500);
    stats_mode_ = 0;
    auto r_guard = bench_scene("Rule Dialog", NavPage::Stats, ModalKind::EditCategoryRule, 500);
    auto r_settings = bench_scene("Settings", NavPage::Settings, ModalKind::None, 500);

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
    auto r_max_sched = bench_scene("Maximized Schedule", NavPage::Schedule, ModalKind::None, 500);
    cal_view_ = 2;
    auto r_max_sched_m = bench_scene("Maximized Schedule Month", NavPage::Schedule, ModalKind::None, 500);
    cal_view_ = 1;
    auto r_max_shelves = bench_scene("Maximized Shelves", NavPage::Shelves, ModalKind::None, 500);
    stats_mode_ = 1;
    auto r_max_stats_act = bench_scene("Maximized Stats Activity", NavPage::Stats, ModalKind::None, 500);
    stats_mode_ = 3; stats_tab_ = 0;
    auto r_max_stats_keys = bench_scene("Maximized Stats Input Keys", NavPage::Stats, ModalKind::None, 500);
    stats_mode_ = 0;
    auto r_max_guard = bench_scene("Maximized Rule Dialog", NavPage::Stats, ModalKind::EditCategoryRule, 500);
    auto r_max_settings = bench_scene("Maximized Settings", NavPage::Settings, ModalKind::None, 500);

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
            << "normal_1060x700_stats_activity_fps=" << r_stats_act.first << " (" << r_stats_act.second << " ms/frame)\n"
            << "normal_1060x700_stats_categories_fps=" << r_stats_cat.first << " (" << r_stats_cat.second << " ms/frame)\n"
            << "normal_1060x700_stats_keys_fps=" << r_stats_keys.first << " (" << r_stats_keys.second << " ms/frame)\n"
            << "normal_1060x700_modal_fps=" << r_modal.first << " (" << r_modal.second << " ms/frame)\n"
            << "normal_1060x700_schedule_week_fps=" << r_sched.first << " (" << r_sched.second << " ms/frame)\n"
            << "normal_1060x700_schedule_month_fps=" << r_sched_m.first << " (" << r_sched_m.second << " ms/frame)\n"
            << "normal_1060x700_shelves_fps=" << r_shelves.first << " (" << r_shelves.second << " ms/frame)\n"
            << "normal_1060x700_rule_dialog_fps=" << r_guard.first << " (" << r_guard.second << " ms/frame)\n"
            << "normal_1060x700_settings_fps=" << r_settings.first << " (" << r_settings.second << " ms/frame)\n"
            << "maximized_res=" << mw_px << "x" << mh_px << "\n"
            << "maximized_today_fps=" << r_max_today.first << " (" << r_max_today.second << " ms/frame)\n"
            << "maximized_stats_fps=" << r_max_stats.first << " (" << r_max_stats.second << " ms/frame)\n"
            << "maximized_stats_activity_fps=" << r_max_stats_act.first << " (" << r_max_stats_act.second << " ms/frame)\n"
            << "maximized_stats_keys_fps=" << r_max_stats_keys.first << " (" << r_max_stats_keys.second << " ms/frame)\n"
            << "maximized_modal_fps=" << r_max_modal.first << " (" << r_max_modal.second << " ms/frame)\n"
            << "maximized_schedule_week_fps=" << r_max_sched.first << " (" << r_max_sched.second << " ms/frame)\n"
            << "maximized_schedule_month_fps=" << r_max_sched_m.first << " (" << r_max_sched_m.second << " ms/frame)\n"
            << "maximized_shelves_fps=" << r_max_shelves.first << " (" << r_max_shelves.second << " ms/frame)\n"
            << "maximized_rule_dialog_fps=" << r_max_guard.first << " (" << r_max_guard.second << " ms/frame)\n"
            << "maximized_settings_fps=" << r_max_settings.first << " (" << r_max_settings.second << " ms/frame)\n"
            << "tray_gpu_released=" << (tray_released_gpu ? "true" : "false") << "\n"
            << "tray_restored_ok=" << (restored_ok ? "true" : "false") << "\n";
    }

    quitting_ = true;
    DestroyWindow(hwnd_);
    return true;
}

bool AppWindow::save_window_png(const std::wstring& path) {
    qa_capture_path_ = path;
    qa_capture_ok_ = false;
    render(true);
    qa_capture_path_.clear();
    return qa_capture_ok_;
}

bool AppWindow::readback_target_png(const std::wstring& path) {
    if (!dc_ || !target_bmp_) return false;
    const D2D1_SIZE_U sz = target_bmp_->GetPixelSize();
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), dpi_, dpi_);
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> cpu;
    if (FAILED(dc_->CreateBitmap(sz, nullptr, 0, &props, cpu.GetAddressOf()))) return false;
    const D2D1_POINT_2U origin{0, 0};
    if (FAILED(cpu->CopyFromBitmap(&origin, target_bmp_.Get(), nullptr))) return false;
    D2D1_MAPPED_RECT mapped{};
    if (FAILED(cpu->Map(D2D1_MAP_OPTIONS_READ, &mapped))) return false;
    const bool ok = write_png24(path, mapped.bits, static_cast<int>(sz.width), static_cast<int>(sz.height),
                                static_cast<int>(mapped.pitch));
    cpu->Unmap();
    return ok;
}

bool AppWindow::run_visual_qa(const std::wstring& out_dir) {
    qa_mode_ = true;
    sightline_.set_frame_capture(true);
    reminder_win_.set_frame_capture(true);
    guard_overlay_.set_frame_capture(true);
    gemini_key_available_ = false;
    sightline_.set_visible(false);
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(out_dir), ec);

    auto settle_and_snap = [&](const std::wstring& name, bool reset_scroll = true) {
        page_anim_ = 1.0f;
        modal_anim_ = (modal_ != ModalKind::None) ? 1.0f : 0.0f;
        tune_modal_anim_ = tune_open_modal_ ? 1.0f : 0.0f;
        nav_pill_y_ = ui::theme::kNavTop + static_cast<int>(page_) * ui::theme::kNavStep;
        if (reset_scroll) {
            scroll_y_ = 0.0f;
            scroll_target_ = 0.0f;
        }
        for (int i = 0; i < 4; ++i) {
            render(true);
            Sleep(15);
        }
        save_window_png(out_dir + L"\\" + name + L".png");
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
    page_ = NavPage::Settings; settle_and_snap(L"06_settings_normal");

    // Modals (NewBlock at normal + hover checklist + scrolled Tune + small window, a new rule, CalibrateMouse, ConfirmClearData)
    page_ = NavPage::Today;
    open_modal(ModalKind::NewBlock);
    settle_and_snap(L"07_modal_newblock");
    strict_help_pinned_ = true;
    settle_and_snap(L"07b_modal_strict_hover");
    strict_help_pinned_ = false;
    comp_more_open_ = true;
    tune_open_modal_ = true;
    tune_modal_anim_ = 1.0f;
    render(true);
    render(true);
    modal_scroll_y_ = std::max(0.0f, modal_content_h_ - modal_viewport_h_);
    modal_scroll_target_ = modal_scroll_y_;
    settle_and_snap(L"07c_modal_tune_scrolled");
    tune_open_modal_ = false;
    tune_modal_anim_ = 0.0f;
    comp_more_open_ = false;
    modal_scroll_y_ = 0.0f;
    modal_scroll_target_ = 0.0f;
    // Repeats: every month on the Nth weekday until a date (with its picker), then weekly with a count
    in_block_title_ = L"Budget check";
    set_composer_repeat_kind(3);
    comp_rep_unit_ = 2;
    comp_rep_monthly_ = MonthlyBy::NthWeekday;
    comp_rep_end_ = 1;
    comp_until_ = comp_date_ + 28;
    render(true);
    open_mini_month(MiniMonthTarget::UntilDay, comp_until_, D2D1::RectF(0, 0, 0, 0));
    settle_and_snap(L"07d_modal_repeat_monthly");
    mm_.open = false;
    comp_rep_unit_ = 1;
    comp_rep_days_ = 0x2Au; // Mon, Wed, Fri
    in_rep_every_ = L"2";
    comp_rep_end_ = 2;
    in_rep_count_ = L"12";
    settle_and_snap(L"07e_modal_repeat_weekly");
    // Problems are told where they are
    in_block_time_ = L"25:00";
    comp_rep_days_ = 0;
    settle_and_snap(L"07f_modal_problems");
    in_block_time_ = L"19:00";
    set_composer_repeat_kind(0);
    in_block_title_.clear();
    resize_win(740, 540);
    settle_and_snap(L"08_modal_small");
    resize_win(1060, 700);
    page_ = NavPage::Stats;
    open_modal(ModalKind::EditCategoryRule);
    settle_and_snap(L"08b_modal_new_rule");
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
        qa_t1.steps = "Read section 4.1\nCopy the three formulas\nDo problems 1 to 5\nCheck the answers";
        qa_t1.launch_target = "https://ocw.mit.edu"; qa_t1.bucket = LifeBucket::Work; qa_t1.strictness = Strictness::L2_Focused;
        // Weekdays, and the day it is now: the app's and the calendar's, which differ until the daily reset
        qa_t1.repeat = RepeatRule::weekly(static_cast<uint8_t>(0x3Eu | (1u << weekday_of(local_day_of(now_epoch()))) | (1u << weekday_of(logical_today(now_epoch())))));
        qa_t1.allowed.exe = "Code.exe, Obsidian.exe";
        qa_t1.pad = settings_.default_pad;
        db_.upsert_task(qa_t1);

        TaskBlock qa_t2{};
        qa_t2.id = "qa_t2"; qa_t2.start_time = "18:00"; qa_t2.end_time = "18:30"; qa_t2.duration_minutes = 30;
        qa_t2.title = "Sketch Practice"; qa_t2.tiny_action = "Draw 1 cube";
        qa_t2.bucket = LifeBucket::Hobby; qa_t2.strictness = Strictness::L1_Gentle; qa_t2.pad = settings_.default_pad;
        const int64_t qa_today = local_day_of(now_epoch());
        qa_t2.start_date = day_key(qa_today);
        db_.upsert_task(qa_t2);

        // Calendar layouts: a short daily block, a long one-off, an overlap that cascades, a monthly rule
        // and a day moved on its own (isolated :memory: QA DB only)
        TaskBlock qa_t3{};
        qa_t3.id = "qa_t3"; qa_t3.title = "Morning Review"; qa_t3.start_time = "09:00"; qa_t3.duration_minutes = 20;
        qa_t3.end_time = "09:20"; qa_t3.bucket = LifeBucket::Work; qa_t3.strictness = Strictness::L1_Gentle;
        qa_t3.repeat = RepeatRule::weekly(0x3Eu); qa_t3.start_date = day_key(qa_today - 21); qa_t3.pad = settings_.default_pad;
        qa_t3.exceptions.push_back(TaskException{day_key(monday_of(qa_today)), false, day_key(monday_of(qa_today)), "10:00", 20});
        db_.upsert_task(qa_t3);

        TaskBlock qa_t4{};
        qa_t4.id = "qa_t4"; qa_t4.title = "Lab Report Draft"; qa_t4.start_time = "15:00"; qa_t4.duration_minutes = 90;
        qa_t4.end_time = "16:30"; qa_t4.bucket = LifeBucket::Work; qa_t4.strictness = Strictness::L2_Focused;
        qa_t4.start_date = day_key(monday_of(qa_today) + 2); qa_t4.pad = settings_.default_pad;
        db_.upsert_task(qa_t4);

        TaskBlock qa_t5{};
        qa_t5.id = "qa_t5"; qa_t5.title = "Office Hours"; qa_t5.start_time = "14:30"; qa_t5.duration_minutes = 30;
        qa_t5.end_time = "15:00"; qa_t5.bucket = LifeBucket::Work; qa_t5.strictness = Strictness::L1_Gentle;
        qa_t5.start_date = day_key(qa_today); qa_t5.pad = settings_.default_pad;
        db_.upsert_task(qa_t5);

        TaskBlock qa_t6{};
        qa_t6.id = "qa_t6"; qa_t6.title = "Read: The Overstory"; qa_t6.start_time = "16:00"; qa_t6.duration_minutes = 60;
        qa_t6.end_time = "17:00"; qa_t6.bucket = LifeBucket::Fun; qa_t6.strictness = Strictness::L1_Gentle;
        qa_t6.repeat = RepeatRule::weekly(0x01u); qa_t6.start_date = day_key(qa_today - 14); qa_t6.pad = settings_.default_pad;
        db_.upsert_task(qa_t6);

        TaskBlock qa_t7{};
        qa_t7.id = "qa_t7"; qa_t7.title = "Budget Review"; qa_t7.start_time = "17:00"; qa_t7.duration_minutes = 25;
        qa_t7.end_time = "17:25"; qa_t7.bucket = LifeBucket::Work; qa_t7.strictness = Strictness::L2_Focused;
        qa_t7.repeat = RepeatRule::monthly_by(MonthlyBy::NthWeekday); qa_t7.start_date = day_key(qa_today - 28);
        qa_t7.pad = settings_.default_pad;
        db_.upsert_task(qa_t7);

        HabitTrigger qa_h{};
        qa_h.id = "qa_h1"; qa_h.title = "Desk Stretch & Water"; qa_h.tiny_action = "Stand up for 2 minutes";
        qa_h.trigger_type = TriggerType::AfterBlock; qa_h.trigger_spec = "After Block"; qa_h.pad = settings_.default_pad;
        db_.upsert_habit(qa_h);

        ShelfItem qa_s{};
        qa_s.id = "qa_s1"; qa_s.shelf = kWatchShelf; qa_s.title = "Frieren"; qa_s.est_minutes = 24;
        qa_s.progress_cursor = "Ep 12"; qa_s.tiny_action = "Watch first 5 min"; qa_s.launch_target = "https://crunchyroll.com";
        db_.upsert_shelf_item(qa_s);

        CategoryRule qa_g{};
        qa_g.id = "qa_g1"; qa_g.category = categories::kDrift; qa_g.bucket = LifeBucket::Fun; qa_g.name = "Short-Form Video";
        qa_g.rules.url = "^https://(www\\.)?(youtube\\.com/shorts|tiktok\\.com)";
        qa_g.daily_limit_sec = 900;
        db_.upsert_category_rule(qa_g);

        CategoryRule qa_g0{};
        qa_g0.id = "qa_g0"; qa_g0.category = categories::kDrift; qa_g0.bucket = LifeBucket::Fun;
        qa_g0.name = "X / Twitter";
        qa_g0.rules.url = "^https://(www\\.)?(x|twitter)\\.com/";
        qa_g0.daily_limit_sec = 0; // 0 min = always blocked
        db_.upsert_category_rule(qa_g0);

        // Discord by its exe and, to show a title match being explained, by "Discord" in a title
        CategoryRule qa_gd{};
        qa_gd.id = "qa_gd"; qa_gd.category = "Fun"; qa_gd.bucket = LifeBucket::Fun; qa_gd.name = "Discord"; qa_gd.rules.exe = "Discord.exe"; qa_gd.rules.title = "Discord";
        qa_gd.daily_limit_sec = 3600; qa_gd.checkin_every_sec = 600;
        db_.upsert_category_rule(qa_gd);

        // Non-divisible check-in interval (7 min limit, check-in every 5 min -> 5m + 2m segments)
        CategoryRule qa_gi{};
        qa_gi.id = "qa_gi"; qa_gi.category = categories::kDrift; qa_gi.bucket = LifeBucket::Fun; qa_gi.name = "Instagram"; qa_gi.rules.url = "^https?://([^/?#]*\\.)?instagram\\.com([/:?#]|$)";
        qa_gi.daily_limit_sec = 420; qa_gi.checkin_every_sec = 300;
        db_.upsert_category_rule(qa_gi);

        const int64_t tnow = now_epoch();
        const std::string qday = sched_.day_bucket(tnow);
        db_.add_usage_span(UsageSpan{"qa_sp1", "qa_g1", "", qday, tnow - 720, tnow - 120, false,
                                     "url", "https://www.youtube.com/shorts", "chrome.exe"}); // 10m used
        db_.add_usage_span(UsageSpan{"qa_sp2", "qa_gd", "", qday, tnow - 1500, tnow - 360, false,
                                     "exe", "Discord.exe", "Discord.exe"}); // 19m
        db_.add_usage_span(UsageSpan{"qa_sp3", "qa_gd", "", qday, tnow - 360, tnow - 120, false,
                                     "title", "Discord", "alacritty.exe"}); // 4m
        db_.add_usage_span(UsageSpan{"qa_sp4", "qa_gi", "", qday, tnow - 300, tnow - 120, false,
                                     "url", "https://www.instagram.com/", "chrome.exe"}); // 3m used

        std::vector<ActivityEvent> qa_evs{
            ActivityEvent{0, qday, tnow - 7200, tnow - 4200, "Code.exe", "app_window_pages.cpp - Visual Studio Code", "", "", "Work", LifeBucket::Work, false},
            ActivityEvent{0, qday, tnow - 4200, tnow - 3000, "chrome.exe", "MIT OCW Classical Mechanics - Google Chrome", "ocw.mit.edu", "https://ocw.mit.edu/courses", "Work", LifeBucket::Work, false},
            ActivityEvent{0, qday, tnow - 3000, tnow - 2400, "AFK", "Away from keyboard", "", "", "AFK", LifeBucket::Rest, true},
            ActivityEvent{0, qday, tnow - 2400, tnow - 1200, "blender.exe", "donut_pt4.blend - Blender", "", "", "Hobby", LifeBucket::Hobby, false},
            ActivityEvent{0, qday, tnow - 1200, tnow - 600, "chrome.exe", "Home / X - Google Chrome", "x.com", "https://x.com/home", "Mindless Drift", LifeBucket::Fun, false},
            ActivityEvent{0, qday, tnow - 600, tnow - 360, "Discord.exe", "#general - Discord", "", "", "Communication", LifeBucket::Work, false},
            ActivityEvent{0, qday, tnow - 360, tnow - 120, "alacritty.exe", "Discord bot logs", "", "", "Work", LifeBucket::Work, false}
        };
        db_.insert_activity_events_bulk(qa_evs);

        // Seed realistic non-consecutive sessions, milestones & hobby/fun activity across 20 days ONLY in :memory: QA DB
        // (intentionally includes open rest days on d=2, d=8, d=14 to verify resilient 17-of-20 consistency!)
        for (int d = 0; d < 20; ++d) {
            if (d == 2 || d == 8 || d == 14) continue; // Open rest days!
            const int64_t ts = tnow - static_cast<int64_t>(d) * 86400;
            const std::string db_day = sched_.day_bucket(ts);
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
            const std::string prev_day = sched_.day_bucket(prev_ts);
            db_.insert_activity_events_bulk({
                ActivityEvent{0, prev_day, prev_ts - 3600, prev_ts - 1200, "chrome.exe", "Home / X", "x.com", "https://x.com", "Mindless Drift", LifeBucket::Fun, false}
            });
        }
        db_.add_milestone_event(MilestoneEvent{0, qday, tnow - 500, "shelf_progress", "Frieren", "Ep 13"});
        db_.add_milestone_event(MilestoneEvent{0, qday, tnow - 400, "off_duty", "Off-Duty Mode", ""});
        db_.add_block_record({0, qday, tnow - 5000, "browser", "x.com", "Home / X", "tier0-drift",
                              "Mindless Drift blocked during Study Physics, Ch.4 Dynamics (Focused)", "Study Physics, Ch.4 Dynamics"});
        db_.add_block_record({0, qday, tnow - 1800, "browser", "YouTube", "Funny Cats Compilation", "decision-2",
                              "Not on task (94%)", "Study Physics, Ch.4 Dynamics"});
        db_.add_block_record({0, qday, tnow - 600, "Discord.exe", "Discord", "#general - Discord", "quota",
                              "Discord daily limit reached (30 / 30 min)", ""});
        db_.upsert_category_rule(CategoryRule{"qa_cr1", MatchRules{"Discord.exe", "", "", "", "", "", "", ""}, "Fun", LifeBucket::Fun, 50});
        db_.upsert_category_rule(CategoryRule{"qa_cr2", MatchRules{"", "", rule_match::site_pattern("ocw.mit.edu"), "", "", "Archive", "", ""},
                                              "Study", LifeBucket::Work, 50});
        db_.reclassify_activity_events(db_.list_category_rules());

        sched_.start_task("qa_t1", false, tnow);
        reload_cache();
    }
    page_ = NavPage::Today; settle_and_snap(L"11_today_active");
    // Lockdown: no Pause, Adjust or Complete; anything else that would end it opens Emergency Exit
    sched_.session().strictness = Strictness::L3_Lockdown;
    settle_and_snap(L"11b_today_lockdown");
    start_task_session("qa_t2", false, "");
    settle_and_snap(L"11c_exit_before_other_block");
    close_modal();
    sched_.session().strictness = Strictness::L2_Focused;
    {
        // Cancelling a block, then a block made from a free-time suggestion with long texts, through the real controls
        const auto press = [&](const char* id) {
            render(true);
            const auto b = std::find_if(buttons_.begin(), buttons_.end(), [&](const HitButton& x) { return x.hash == hash_cstr(id); });
            if (b == buttons_.end()) return false;
            const auto fn = b->on_click; // it may rebuild the buttons
            fn();
            return true;
        };
        {   // Completed by accident: undone on the card, in the toast, and later by its tick
            std::ofstream rep{std::filesystem::path(out_dir + L"\\qa_undo_check.txt")};
            rep << std::boolalpha;
            const ActiveSession before = sched_.session();
            const int shipped = telemetry_.shipped_blocks_total;
            const auto is_done = [&]() { return task_completed_for_day(*db_.get_task("qa_t1"), sched_.day_bucket(now_epoch())); };
            const auto goes_on = [&]() {
                return sched_.session().active && sched_.session().task_id == "qa_t1" && sched_.session().remaining_seconds == before.remaining_seconds &&
                       !is_done() && telemetry_.shipped_blocks_total == shipped && !ask_next_ && !toast_has_undo_;
            };
            rep << "completed=" << (press("t_done") && !sched_.session().active && is_done() && toast_has_undo_) << "\n";
            settle_and_snap(L"11a2_today_completed");
            prompt_what_next();
            DwmFlush();
            Sleep(80);
            const float sc = reminder_win_.dpi_scale();
            const D2D1_RECT_F p = reminder_win_.panel_rect_dip();
            reminder_win_.save_last_frame_png(out_dir + L"\\11a3_block_over_undo.png",
                RECT{static_cast<LONG>(p.left * sc) - 10, static_cast<LONG>(p.top * sc) - 10, static_cast<LONG>(p.right * sc) + 10, static_cast<LONG>(p.bottom * sc) + 10});
            reminder_win_.press(static_cast<int>(reminder_win_.card().buttons.size()) - 1);
            rep << "undone_on_card=" << (goes_on() && !reminder_win_.is_visible()) << "\n";
            press("t_done");
            prompt_what_next();
            rep << "undone_in_toast=" << (press("tst_undo") && goes_on() && !reminder_win_.is_visible()) << "\n";
            press("t_done");
            ask_next_ = false;
            toast_until_ms_ = 0; toast_msg_.clear(); toast_has_undo_ = false;
            rep << "unticked=" << (press("td_qa_t1") && !is_done() && !sched_.session().active && telemetry_.shipped_blocks_total == shipped) << "\n";
            settle_and_snap(L"11a4_today_not_done");
            rep << "ticked_again=" << (press("tst_undo") && is_done() && telemetry_.shipped_blocks_total == shipped + 1) << "\n";
            page_ = NavPage::Schedule;
            cal_anchor_ = logical_today(now_epoch()); // the day it was completed for, maybe in last week's view
            cal_select("qa_t1", cal_anchor_, cal_anchor_);
            toast_until_ms_ = 0; toast_msg_.clear(); toast_has_undo_ = false;
            settle_and_snap(L"11a5_schedule_done");
            rep << "undone_in_schedule=" << (press("cal_d_undone") && !is_done()) << "\n";
            settle_and_snap(L"11a6_schedule_not_done");
            rep << "done_again_in_schedule=" << (press("tst_undo") && is_done()) << "\n";
            cal_go_today();
            page_ = NavPage::Today;
            sched_.stop_active(now_epoch(), false);
            sched_.mark_not_done("qa_t1", sched_.day_bucket(now_epoch()), now_epoch());
            count_shipped(-1);
            rep << "no_undo_for_a_stopped_one=" << (sched_.start_task("qa_t1", false, now_epoch()) && (sched_.stop_active(now_epoch(), false), !sched_.can_undo_complete())) << "\n";
            sched_.start_task("qa_t1", false, now_epoch());
            sched_.session() = before;
            reload_cache();
        }
        const auto show_suggestion = [&](const wchar_t* name) {
            render(true);
            scroll_y_ = scroll_target_ = std::max(0.0f, content_height_ - viewport_height_);
            settle_and_snap(name, /*reset_scroll=*/false);
        };
        sched_.session().elapsed_seconds = kCancelStrictSec;
        const bool strict_kept = !press("t_cancel");
        sched_.session().elapsed_seconds = 0;
        const bool cancelled = press("t_cancel") && !sched_.session().active && !db_.get_task("qa_t1")->active;
        show_suggestion(L"11d_suggestion");
        toast_until_ms_ = 0; toast_msg_.clear();
        const auto type = [&](const wchar_t* s) { for (; *s; ++s) on_char(*s); };
        const bool filled = press("sg_new") && modal_ == ModalKind::NewBlock && editing_id_.empty() && in_block_title_ == L"Frieren" && composer_duration() == 24 &&
                            comp_bucket_ == 2 && in_steps_.front() == L"Watch first 5 min" && in_block_launch_ == L"https://crunchyroll.com";
        settle_and_snap(L"11e_block_from_suggestion");
        focused_field_ = TextFieldId::BlockDescription;
        type(L"Watch episode 12 with the art book open, and note how the backgrounds change between the village and the road.");
        on_key_down(VK_RETURN);
        type(L"Drawing references on Pixiv belong to it.");
        focus_step(0);
        select_all_text();
        type(L"Open the episode, put the sketchbook and both pencils on the desk, and write the date and the episode number at the top of a new page before pressing play");
        on_key_down(VK_RETURN);
        type(L"Second step");
        render(true);
        on_key_down(VK_UP);
        const bool up_one = focused_field_ == TextFieldId::Step0;
        render(true);
        const size_t end = edit_state().caret;
        on_key_down(VK_UP); // to the line above, in the same step
        const bool up_line = focused_field_ == TextFieldId::Step0 && edit_state().caret < end;
        settle_and_snap(L"11f_long_description_and_step");
        reveal_focus_ = true;
        render(true);
        modal_scroll_y_ = modal_scroll_target_;
        settle_and_snap(L"11f2_long_step_editor", /*reset_scroll=*/false);
        submit_active_modal();
        const auto made = std::find_if(tasks_.begin(), tasks_.end(), [](const TaskBlock& x) { return x.title == "Frieren"; });
        bool saved = false;
        if (made != tasks_.end()) {
            const std::string id = made->id;
            saved = made->description.find("road.\nDrawing") != std::string::npos && made->tiny_action.size() > 120 && made->steps == "Second step" && !db_.list_shelf_items().empty();
            steps_open_ = id;
            settle_and_snap(L"11g_long_steps_to_read");
            steps_open_.clear();
            sched_.start_task(id, false, now_epoch());
            reload_cache();
            saved = saved && sched_.session().description == db_.get_task(id)->description;
            settle_and_snap(L"11h_long_checklist");
            sched_.toggle_step(0);
            resize_win(740, 540);
            settle_and_snap(L"11i_long_checklist_ticked_small");
            resize_win(1060, 700);
            sched_.cancel_active(now_epoch());
            db_.delete_task(id);
        }
        std::ofstream{std::filesystem::path(out_dir + L"\\qa_cancel_check.txt")}
            << std::boolalpha << "strict_kept_after_a_minute=" << strict_kept << "\ncancelled=" << cancelled << "\nblock_filled_in=" << filled
            << "\nup_goes_to_step=" << up_one << "\nup_goes_a_line=" << up_line << "\nlong_texts_saved=" << saved << "\n";
        toast_until_ms_ = 0; toast_msg_.clear();
        focused_field_ = TextFieldId::None;
        {
            // A daily block moved for today only: Today lists it at today's time and in its place, and its dialog says so
            const int64_t today = logical_today(now_epoch());
            TaskBlock m{};
            m.id = "qa_moved"; m.title = "Study Japanese Grammar"; m.start_time = "10:30"; m.end_time = "11:00"; m.duration_minutes = 30;
            m.tiny_action = "Open the grammar guide"; m.repeat = RepeatRule::daily(); m.start_date = day_key(today - 7); m.pad = settings_.default_pad;
            m.exceptions.push_back(TaskException{day_key(today), false, day_key(today), "19:30", 30});
            db_.upsert_task(m);
            reload_cache();
            refresh_today();
            const auto row = std::find_if(today_rows_.begin(), today_rows_.end(), [&](const TodayRow& x) { return tasks_[x.task].id == m.id; });
            const bool time_ok = row != today_rows_.end() && clock_of(row->start_epoch_s) == "19:30";
            const bool sorted = std::is_sorted(today_rows_.begin(), today_rows_.end(), [](const TodayRow& a, const TodayRow& b) { return a.start_epoch_s < b.start_epoch_s; });
            const bool digest_ok = build_real_coach_digest().find("- Today 19:30 [ ] Study Japanese Grammar") != std::string::npos;
            std::ofstream{std::filesystem::path(out_dir + L"\\qa_moved_check.txt")}
                << std::boolalpha << "today_shows_todays_time=" << time_ok << "\ntoday_by_time=" << sorted << "\ndigest_shows_todays_time=" << digest_ok << "\n";
            render(true);
            scroll_y_ = scroll_target_ = std::min(260.0f, std::max(0.0f, content_height_ - viewport_height_));
            settle_and_snap(L"11j_today_moved_block", /*reset_scroll=*/false);
            open_edit_task(m);
            render(true);
            modal_scroll_y_ = modal_scroll_target_ = std::clamp(modal_content_h_ - modal_viewport_h_, 0.0f, 260.0f);
            settle_and_snap(L"11k_edit_moved_block");
            close_modal();
            db_.delete_task(m.id);
        }
        sched_.start_task("qa_t1", false, now_epoch());
        reload_cache();
    }
    for (const int d : {0, 1}) db_.mark_task_completed_for_day("qa_t3", day_key(monday_of(local_day_of(now_epoch())) + d)); // struck through, also when cut short
    reload_cache();
    page_ = NavPage::Schedule; settle_and_snap(L"12_schedule_populated");
    {
        // Calendar states: the side panel, a selected block, Day and Month views, quick add, the
        // "this day or all days" question and the mini month
        const int64_t qday = local_day_of(now_epoch());
        cal_overview_open_ = true;
        settle_and_snap(L"12d_schedule_overview");
        cal_overview_open_ = false;
        cal_select("qa_t3", monday_of(qday), monday_of(qday));
        settle_and_snap(L"12e_schedule_selected_moved");
        cal_select("qa_t1", qday, qday);
        settle_and_snap(L"12e2_schedule_selected");
        cal_clear_selection();
        cal_set_view(0);
        settle_and_snap(L"12f_schedule_day");
        cal_set_view(2);
        settle_and_snap(L"12g_schedule_month");
        cal_set_view(1);
        render(true);
        cal_qa_ = CalQuickAdd{true, qday, 19 * 60 + 30, 20 * 60 + 15, 1, {}};
        in_quick_title_ = L"Guitar Chord Changes";
        focused_field_ = TextFieldId::QuickTitle;
        settle_and_snap(L"12h_schedule_quick_add");
        cal_close_popovers();
        render(true);
        for (const auto& hit : cal_event_hits_) {
            const CalItem& it = cal_items_[static_cast<size_t>(hit.day_idx)][static_cast<size_t>(hit.item_idx)];
            if (tasks_[it.task].id != "qa_t1") continue;
            cal_ask_scope(CalScopeKind::Move, tasks_[it.task], it.o, hit.rect, []() {}, []() {});
            break;
        }
        settle_and_snap(L"12i_schedule_scope");
        cal_close_popovers();
        render(true);
        open_mini_month(MiniMonthTarget::CalendarRange, qday, D2D1::RectF(content_clip_.left + 128.0f, content_clip_.top + 42.0f,
                                                                           content_clip_.left + 330.0f, content_clip_.top + 74.0f));
        settle_and_snap(L"12j_schedule_mini_month");
        mm_.open = false;
        cal_step(1);
        settle_and_snap(L"12k_schedule_next_week");
        cal_go_today();
    }
    {
        // The calendar's gestures through the real pointer handlers (DIP coordinates), checked in the QA DB
        std::ofstream rep{std::filesystem::path(out_dir + L"\\qa_calendar_check.txt")};
        const int64_t qday = local_day_of(now_epoch());
        const int64_t mon = monday_of(qday);
        cal_set_view(1);
        render(true);
        render(true);
        const auto col_x = [&](int64_t day) {
            for (const auto& [r, di] : cal_col_hits_) if (cal_first_ + di == day) return (r.left + r.right) * 0.5f;
            return -1.0f;
        };
        const auto min_y = [&](int minute) { return cal_body_top_ + static_cast<float>(minute) / 60.0f * cal_hour_h_; };
        const auto click_button = [&](const char* id) {
            render(true);
            const uint64_t hk = hash_cstr(id);
            for (auto it = buttons_.rbegin(); it != buttons_.rend(); ++it) {
                if (it->hash == hk && it->on_click) { auto cb = it->on_click; cb(); return true; }
            }
            return false;
        };
        const auto find_task = [&](const std::string& title) -> const TaskBlock* {
            for (const auto& t : tasks_) if (t.title == title) return &t;
            return nullptr;
        };
        const auto hit_of = [&](const std::string& id, int64_t day) -> const CalEventHit* {
            for (const auto& h : cal_event_hits_) {
                const CalItem& it = cal_items_[static_cast<size_t>(h.day_idx)][static_cast<size_t>(h.item_idx)];
                if (tasks_[it.task].id == id && it.o.day == day) return &h;
            }
            return nullptr;
        };
        // Saturday 11:00 to 12:00 is empty in the QA week and in view
        const int64_t sat = mon + 5, sun = mon + 6;
        cal_scroll_y_ = cal_scroll_target_ = std::clamp(10.0f * cal_hour_h_, 0.0f, std::max(0.0f, cal_content_h_ - cal_viewport_h_));
        render(true);
        const float sx = col_x(sat);
        on_mouse_move(sx, min_y(11 * 60 + 2));
        on_mouse_down(sx, min_y(11 * 60 + 2));
        on_mouse_move(sx, min_y(11 * 60 + 20));
        on_mouse_move(sx, min_y(11 * 60 + 58));
        on_mouse_up(sx, min_y(11 * 60 + 58));
        const bool qa_open = cal_qa_.open && cal_qa_.day == sat && cal_qa_.start == 11 * 60 && cal_qa_.end == 12 * 60;
        in_quick_title_ = L"QA Created";
        cal_quick_add_commit(); // without a first step it asks for one
        const bool asks_step = cal_qa_.open && focused_field_ == TextFieldId::QuickStep;
        in_quick_step_ = L"Open it";
        cal_quick_add_commit();
        const TaskBlock* created = find_task("QA Created");
        const bool create_ok = qa_open && asks_step && created && created->start_date == day_key(sat) && created->start_time == "11:00" &&
                               created->duration_minutes == 60;
        rep << "drag_create_quick_add=" << (create_ok ? "true" : "false") << "\n";
        settle_and_snap(L"12l_schedule_selected_weekend");

        // Move it to Sunday, 30 min later, then undo
        render(true);
        bool move_ok = false, undo_ok = false;
        if (created) {
            const std::string cid = created->id;
            if (const CalEventHit* h = hit_of(cid, sat)) {
                const float x0 = (h->rect.left + h->rect.right) * 0.5f, y0 = h->rect.top + 8.0f;
                on_mouse_move(x0, y0);
                on_mouse_down(x0, y0);
                on_mouse_move(x0 + 3.0f, y0 + 6.0f);
                on_mouse_move(col_x(sun), y0 + cal_hour_h_ * 0.5f);
                on_mouse_up(col_x(sun), y0 + cal_hour_h_ * 0.5f);
                const auto moved = db_.get_task(cid);
                move_ok = moved && moved->start_date == day_key(sun) && moved->start_time == "11:30";
                perform_undo();
                const auto back = db_.get_task(cid);
                undo_ok = back && back->start_date == day_key(sat) && back->start_time == "11:00";
            }
        }
        rep << "drag_move_one_off=" << (move_ok ? "true" : "false") << "\n";
        rep << "undo_move=" << (undo_ok ? "true" : "false") << "\n";

        // Lengthen Tuesday's Morning Review by 30 min, on that day only
        cal_scroll_y_ = cal_scroll_target_ = std::clamp(8.0f * cal_hour_h_, 0.0f, std::max(0.0f, cal_content_h_ - cal_viewport_h_));
        render(true);
        bool resize_ok = false;
        if (const CalEventHit* h = hit_of("qa_t3", mon + 1)) {
            const float x0 = (h->rect.left + h->rect.right) * 0.5f, y0 = h->full.bottom - 2.0f;
            on_mouse_move(x0, y0);
            on_mouse_down(x0, y0);
            on_mouse_move(x0, y0 + 6.0f);
            on_mouse_move(x0, y0 + cal_hour_h_ * 0.5f);
            on_mouse_up(x0, y0 + cal_hour_h_ * 0.5f);
            const bool asked = cal_scope_.open && cal_scope_.kind == CalScopeKind::Resize;
            click_button("sc_one");
            const auto t3 = db_.get_task("qa_t3");
            const TaskException* ex = t3 ? find_exception(*t3, mon + 1) : nullptr;
            resize_ok = asked && ex && !ex->skipped && ex->duration_minutes == 50 && ex->day == day_key(mon + 1) &&
                        t3->duration_minutes == 20;
        }
        rep << "resize_this_day_only=" << (resize_ok ? "true" : "false") << "\n";

        // Delete Wednesday's Morning Review only
        cal_select("qa_t3", mon + 2, mon + 2);
        render(true);
        cal_delete_selected(D2D1::RectF(400.0f, 300.0f, 500.0f, 320.0f));
        const bool del_asked = cal_scope_.open && cal_scope_.kind == CalScopeKind::Delete;
        click_button("sc_one");
        const auto t3 = db_.get_task("qa_t3");
        const TaskException* skipped = t3 ? find_exception(*t3, mon + 2) : nullptr;
        rep << "delete_this_day_only=" << ((del_asked && skipped && skipped->skipped) ? "true" : "false") << "\n";
        render(true);
        rep << "wednesday_gone_from_grid=" << (hit_of("qa_t3", mon + 2) == nullptr ? "true" : "false") << "\n";
        cal_clear_selection();
        cal_go_today();
    }
    page_ = NavPage::Shelves; shelf_id_ = kWatchShelf; settle_and_snap(L"13_shelves_populated");
    open_edit_shelf_list(*shelf_list(kWatchShelf));
    settle_and_snap(L"13b_modal_edit_shelf");
    in_shelf_name_ = L"pending"; // taken by another list
    submit_active_modal();
    settle_and_snap(L"13c_modal_shelf_name_taken");
    close_modal();
    {
        std::ofstream rep{std::filesystem::path(out_dir + L"\\qa_shelf_check.txt")};
        // Added through the dialog, then enough lists that their buttons need a second row
        open_modal(ModalKind::EditShelf);
        for (const wchar_t c : std::wstring(L"To-Read")) on_char(c);
        comp_shelf_bucket_ = 1;
        submit_active_modal();
        const Shelf* added = shelf_list(shelf_id_);
        rep << "added_and_shown=" << (added && added->name == "To-Read" && shelf_lists_.back().id == added->id && modal_ == ModalKind::None ? "true" : "false") << "\n";
        std::vector<int> extra{shelf_id_};
        for (const char* n : {"Podcasts", "Recipes to try", "Weekend projects", "Museums and exhibitions"}) extra.push_back(db_.upsert_shelf(Shelf{-1, n, LifeBucket::Fun}));
        reload_cache();
        settle_and_snap(L"13d_shelves_many");
        SetWindowPos(hwnd_, HWND_TOPMOST, 40, 40, 720, 520, SWP_SHOWWINDOW); // the smallest window
        settle_and_snap(L"13d2_shelves_smallest");
        SetWindowPos(hwnd_, HWND_TOPMOST, 40, 40, 1060, 700, SWP_SHOWWINDOW);
        open_modal(ModalKind::NewShelfItem);
        settle_and_snap(L"13e_modal_item_many_shelves");
        close_modal();
        // Deleting a list with an item, and undo
        shelf_id_ = kWatchShelf;
        const size_t lists = shelf_lists_.size(), count = shelves_.size();
        delete_shelf_list(*shelf_list(kWatchShelf));
        const bool gone = shelf_lists_.size() == lists - 1 && shelves_.size() == count - 1 && shelf_list(shelf_id_);
        settle_and_snap(L"13f_shelf_deleted");
        perform_undo();
        rep << "deleted_with_items=" << (gone ? "true" : "false") << "\n";
        rep << "undo_restores=" << (shelf_lists_.size() == lists && shelves_.size() == count && shelf_lists_[1].id == kWatchShelf && shelf_id_ == kWatchShelf ? "true" : "false") << "\n";
        const auto keep_lists = shelf_lists_;
        const auto keep_items = shelves_;
        for (const Shelf& s : keep_lists) db_.delete_shelf(s.id);
        reload_cache();
        settle_and_snap(L"13g_shelves_none");
        for (const Shelf& s : keep_lists) if (std::find(extra.begin(), extra.end(), s.id) == extra.end()) db_.upsert_shelf(s);
        for (const ShelfItem& i : keep_items) db_.upsert_shelf_item(i);
        reload_cache();
        shelf_id_ = 0;
        toast_until_ms_ = 0; toast_msg_.clear(); toast_has_undo_ = false;
    }
    page_ = NavPage::Stats;
    stats_mode_ = 2;
    {
        // A terminal whose title names Discord: the last window's line says what it counts toward
        live_fg_.exe_name = live_snap_.app_exe = "alacritty.exe";
        live_fg_.window_title = live_snap_.window_title = "Discord bot logs";
        last_target_ = GuardTarget{live_snap_.app_exe, live_snap_.window_title, "", "", ""};
    }
    toast_until_ms_ = 0; toast_msg_.clear(); toast_has_undo_ = false;
    category_limited_ = true;
    refresh_category_usage();
    settle_and_snap(L"14_categories_with_limits");
    category_limited_ = false;
    category_sort_ = categories::Sort::Name; category_descending_ = false;
    refresh_category_view();
    settle_and_snap(L"14a_categories_by_name");
    category_sort_ = categories::Sort::Usage; category_descending_ = true;
    refresh_category_view();

    if (const auto with_checkins = std::find_if(category_rules_.begin(), category_rules_.end(),
                                                [](const CategoryRule& r) { return r.checkin_every_sec > 0 && !r.rules.exe.empty(); });
        with_checkins != category_rules_.end()) {
        const CategoryRule limited = *with_checkins;
        open_edit_category_rule(limited);
        settle_and_snap(L"14b_modal_edit_limited_rule");
        on_mouse_wheel(-4000);
        modal_scroll_y_ = modal_scroll_target_;
        comp_off_duty_ = true;
        settle_and_snap(L"14b0_modal_edit_limit_fields");
        in_limit_mins_ = L"0";
        focused_field_ = TextFieldId::None;
        comp_off_duty_ = false;
        settle_and_snap(L"14b0b_modal_edit_always_blocked");
        in_limit_mins_ = std::to_wstring(limited.daily_limit_sec / 60);
        on_mouse_wheel(4000);
        modal_scroll_y_ = modal_scroll_target_;
        const auto field = [this](TextFieldId id) -> std::wstring& { return *rule_field_buffer(id); };
        // An exclusion: its time is listed apart
        field(TextFieldId::RuleNotTitle) = L"bot logs";
        settle_and_snap(L"14b1_modal_rule_excluded");
        // A pattern that does not compile is told under its kind, live
        field(TextFieldId::RuleNotTitle) = L"bot (";
        settle_and_snap(L"14b2_modal_rule_bad_regex");
        // An exe that is not a full file name
        field(TextFieldId::RuleNotTitle).clear();
        field(TextFieldId::RuleExe) = L"Discord";
        settle_and_snap(L"14b3_modal_rule_bad_exe");
        // Recent apps: opened from the chevron, then narrowed by typing
        field(TextFieldId::RuleExe) = L"Discord.exe";
        focused_field_ = TextFieldId::RuleExe;
        open_app_suggestions(TextFieldId::RuleExe, /*typing=*/false);
        settle_and_snap(L"14b5_modal_rule_suggestions");
        for (const wchar_t c : std::wstring(L", ch")) on_char(c);
        settle_and_snap(L"14b6_modal_rule_suggestions_typed");
        on_key_down(VK_RETURN); // takes "chrome.exe" and leaves the dialog open
        settle_and_snap(L"14b7_modal_rule_suggestion_taken");
        // Every kind added, then the end of the scrolled dialog
        rule_rows_ = 0b1111;
        field(TextFieldId::RuleUrl) = L"^https://discord\\.com/";
        field(TextFieldId::RulePackage) = L"^com\\.discord$";
        settle_and_snap(L"14b4_modal_rule_all_rows");
        on_mouse_wheel(-4000);
        modal_scroll_y_ = modal_scroll_target_; // settled
        settle_and_snap(L"14b8_modal_rule_all_rows_scrolled");
        close_modal();
    }
    if (!tasks_.empty()) {
        page_ = NavPage::Schedule;
        open_edit_task(tasks_.front());
        settle_and_snap(L"12b_modal_edit_block");
        close_modal();
        // A browser in Allowed apps is rejected inline (pages are judged one by one instead)
        if (const auto focused = db_.get_task("qa_t1")) open_edit_task(*focused);
        toast_until_ms_ = 0; toast_msg_.clear(); toast_has_undo_ = false;
        if (comp_strict_ != Strictness::L1_Gentle) {
            in_rules_[0] = L"zen.exe";
            modal_submit_attempted_ = true;
            render(true); // measure the form, then scroll to the inline message at its end
            modal_scroll_y_ = modal_scroll_target_ = std::max(0.0f, modal_content_h_ - modal_viewport_h_);
            settle_and_snap(L"12c_modal_edit_block_browser_allowed");
            modal_scroll_y_ = modal_scroll_target_ = 0.0f;
            modal_submit_attempted_ = false;
            // In a combination a browser is fine too
            in_rules_[0] = L"Code.exe";
            in_rule_sets_ = {{L"chrome.exe", L"Physics", L"", L""}};
            render(true);
            modal_scroll_y_ = modal_scroll_target_ = std::max(0.0f, modal_content_h_ - modal_viewport_h_);
            settle_and_snap(L"12c3_modal_edit_block_combination", /*reset_scroll=*/false);
            in_rule_sets_.clear();
            in_rules_[0] = L"zen.exe";
            // With an exclusion it is fine, and the message goes
            in_rules_[1] = L""; in_rules_[2] = L""; in_rules_[3] = L"YouTube"; rule_rows_ = 0b0011;
            render(true);
            modal_scroll_y_ = modal_scroll_target_ = std::max(0.0f, modal_content_h_ - modal_viewport_h_);
            settle_and_snap(L"12c2_modal_edit_block_browser_except");
        }
        close_modal();
    }

    // Remaining dialogs, so every dialog's spacing is inspected
    page_ = NavPage::Today;
    open_modal(ModalKind::NewBlock);
    comp_bucket_ = 1; // Focused guards a Hobby block as it does Work
    strict_help_pinned_ = true;
    render(true); // measure the form, then scroll to Focus
    modal_scroll_y_ = modal_scroll_target_ = std::clamp(modal_content_h_ - modal_viewport_h_, 0.0f, 460.0f);
    settle_and_snap(L"19a0_modal_newblock_hobby_focused");
    modal_scroll_y_ = modal_scroll_target_ = 0.0f;
    open_modal(ModalKind::NewHabit);
    settle_and_snap(L"19a_modal_newhabit");
    comp_habit_trigger_ = TriggerType::Clock; // a habit saved with a clock time
    in_block_title_ = L"Drink water";
    in_block_time_ = L"9h";
    submit_active_modal();
    settle_and_snap(L"19a2_modal_habit_clock_invalid");
    open_modal(ModalKind::NewShelfItem);
    settle_and_snap(L"19b_modal_shelf_item");
    // A length of its own: one out of range is told, a good one is saved and shown again
    bool item_length_ok = false;
    {
        in_shelf_title_ = L"QA long episode";
        comp_shelf_id_ = kWatchShelf;
        comp_dur_custom_ = true;
        in_block_dur_ = L"3";
        submit_active_modal();
        const bool refused = modal_ == ModalKind::NewShelfItem && focused_field_ == TextFieldId::BlockDuration;
        settle_and_snap(L"19b1_modal_shelf_item_duration_invalid");
        in_block_dur_ = L"50";
        submit_active_modal();
        const auto it = std::find_if(shelves_.begin(), shelves_.end(), [](const ShelfItem& i) { return i.title == "QA long episode"; });
        if (it != shelves_.end()) {
            const ShelfItem saved = *it;
            open_edit_shelf(saved);
            settle_and_snap(L"19b1b_modal_shelf_item_50_min");
            item_length_ok = refused && saved.est_minutes == 50 && comp_dur_custom_ && composer_duration() == 50;
            db_.delete_shelf_item(saved.id);
            reload_cache();
        }
        open_modal(ModalKind::NewShelfItem);
    }
    // Save with no title: the problem is told and the title gets focus
    submit_active_modal();
    settle_and_snap(L"19b2_modal_shelf_item_invalid");
    // Tab past the last field reaches the footer, which shows a focus ring
    in_shelf_title_ = L"Severance";
    for (int i = 0; i < 6 && focused_btn_hash_ == 0; ++i) cycle_modal_field(false);
    settle_and_snap(L"19b3_modal_shelf_item_focus_ring");
    route_footer_key(VK_RIGHT);
    settle_and_snap(L"19b4_modal_shelf_item_focus_cancel");
    // A toast while a dialog is open keeps clear of the dialog
    show_toast(L"Rule deleted", true);
    settle_and_snap(L"19b5_modal_toast_clear");
    toast_until_ms_ = 0; toast_msg_.clear(); toast_has_undo_ = false;
    in_shelf_title_.clear();
    open_modal(ModalKind::BarrierTriage);
    settle_and_snap(L"19c_modal_adjust_block");
    if (!tasks_.empty()) adjust_task_id_ = tasks_.front().id;
    settle_and_snap(L"19c2_modal_adjust_delayed_block");
    open_modal(ModalKind::PauseBlock);
    in_pause_note_ = L"Problem 4, part b";
    settle_and_snap(L"19d_modal_pause");
    in_pause_note_.clear();
    submit_active_modal();
    settle_and_snap(L"19d2_modal_pause_no_step");
    shelf_id_ = 0;
    open_modal(ModalKind::NewShelfItem);
    in_shelf_title_ = L"Lab report";
    comp_due_day_ = day_key(local_day_of(now_epoch()) + 1);
    submit_active_modal();
    settle_and_snap(L"19d3_modal_todo_item_due");
    // Plan Today, empty of nothing, then with something of each kind (isolated :memory: QA DB only)
    {
        const int64_t today = logical_today(now_epoch());
        const std::string a = planner_.add("Pay the electricity bill", "Open the banking site", day_key(today));
        const std::string b = planner_.add("Call the dentist", "Find the number", day_key(today + 4));
        const std::string c = planner_.add("Sort the desk drawer", "", "");
        TaskBlock y{};
        y.id = "qa_yday"; y.title = "Lab report, results section"; y.start_date = day_key(today - 1); y.start_time = "16:00";
        y.duration_minutes = 45; y.tiny_action = "Paste the table"; y.steps = "Make the two charts\nWrite the results\nSend it to Sam";
        db_.upsert_task(y);
        close_modal();
        reload_cache();
        page_ = NavPage::Today;
        const ActiveSession unticked = sched_.session();
        sched_.session().checklist = checklist::fresh({"Write Problem 1 variables", "Read section 4.1", "Copy the three formulas", "Do problems 1 to 5", "Check the answers"});
        sched_.session().soft_ended = false;
        sched_.toggle_step(0); sched_.toggle_step(1);
        settle_and_snap(L"23_checklist");
        in_hero_step_ = L"Ask Sam about problem 3";
        focused_field_ = TextFieldId::HeroStep;
        on_key_down(VK_RETURN);
        const bool added = sched_.session().checklist.size() == 6 && sched_.session().checklist.back().extra && in_hero_step_.empty();
        focused_field_ = TextFieldId::None;
        for (size_t i = 2; i < 6; ++i) sched_.toggle_step(i);
        settle_and_snap(L"23b_checklist_all_done");
        const bool still_runs = sched_.session().active && !sched_.session().soft_ended;
        resize_win(1560, 860);
        sched_.toggle_step(3);
        settle_and_snap(L"23c_checklist_wide");
        resize_win(740, 540);
        settle_and_snap(L"23d_checklist_small");
        resize_win(1060, 700);
        open_edit_task(*db_.get_task("qa_yday"));
        focus_step(1);
        render(true); modal_scroll_y_ = modal_scroll_target_;
        settle_and_snap(L"23e_edit_steps", /*reset_scroll=*/false);
        const size_t n0 = in_steps_.size();
        on_key_down(VK_RETURN);                                  // a new empty step after the second
        const bool inserted = in_steps_.size() == n0 + 1 && in_steps_[2].empty() && focused_field_ == static_cast<TextFieldId>(static_cast<int>(TextFieldId::Step0) + 2);
        on_key_down(VK_BACK);                                    // and gone again
        const bool removed = in_steps_.size() == n0 && focused_field_ == static_cast<TextFieldId>(static_cast<int>(TextFieldId::Step0) + 1);
        paste_steps(n0 - 1, {"One more", "And another"});
        const bool pasted = typed_steps().size() == 6 && typed_steps().back() == "And another";
        submit_active_modal();
        const auto edited = db_.get_task("qa_yday");
        const bool saved = modal_ == ModalKind::None && edited && edited->tiny_action == "Paste the table" &&
                           checklist::steps_of(edited->tiny_action, edited->steps).size() == 6;
        std::ofstream{std::filesystem::path(out_dir + L"\\qa_steps_check.txt")}
            << "step_added_for_now=" << (added ? "true" : "false") << "\nall_ticked_still_runs=" << (still_runs ? "true" : "false")
            << "\nenter_inserts=" << (inserted ? "true" : "false") << "\nbackspace_removes=" << (removed ? "true" : "false")
            << "\npaste_adds=" << (pasted ? "true" : "false") << "\nedit_saved=" << (saved ? "true" : "false") << "\n";
        db_.upsert_task(y);
        reload_cache();
        sched_.session() = unticked;
        const ActiveSession running = sched_.session();
        sched_.session() = ActiveSession{};
        steps_open_ = "qa_yday";
        page_ = NavPage::Today;
        settle_and_snap(L"20_today_todo");
        scroll_y_ = scroll_target_ = 400.0f;
        settle_and_snap(L"23f_todo_steps", /*reset_scroll=*/false);
        steps_open_ = "qa_t1";
        settle_and_snap(L"23g_block_steps");
        steps_open_ = "qa_yday";
        resize_win(1920, 1040);
        settle_and_snap(L"20d_today_todo_wide");
        resize_win(1060, 700);
        steps_open_.clear();
        in_capture_ = L"Return library books by Friday";
        focused_field_ = TextFieldId::CaptureStep;
        reveal_focus_ = true;
        render(true);
        scroll_y_ = scroll_target_;
        settle_and_snap(L"20b_today_todo_adding", /*reset_scroll=*/false);
        in_capture_.clear();
        open_plan(/*cover=*/false);
        settle_and_snap(L"21_plan");
        plan_toggle(a);
        plan_toggle("qa_yday");
        plan_toggle(c);
        settle_and_snap(L"21b_plan_picked");
        {   // Another length for today: typed, kept while the next digits are not a length yet, never out of range
            const auto minutes_of_a = [&]() { return plan_picks_.front().minutes; };
            plan_minutes_id_ = a;
            in_plan_minutes_ = L"25";
            focused_field_ = TextFieldId::PlanMinutes;
            select_all_text();
            on_char(L'3'); const bool waits = minutes_of_a() == 25;
            on_char(L'0'); const bool typed_ok = minutes_of_a() == 30;
            settle_and_snap(L"21b2_plan_typing_length");
            on_key_down(VK_RETURN);
            const bool left = focused_field_ == TextFieldId::None && minutes_of_a() == 30;
            settle_and_snap(L"21b3_plan_custom_length");
            std::ofstream{std::filesystem::path(out_dir + L"\\qa_durations_check.txt")}
                << "item_length_saved=" << (item_length_ok ? "true" : "false") << "\nplan_waits_for_digits=" << (waits ? "true" : "false")
                << "\nplan_length_typed=" << (typed_ok ? "true" : "false") << "\nenter_keeps_it=" << (left ? "true" : "false") << "\n";
        }
        plan_commit(true); // the third still needs its first step
        settle_and_snap(L"21c_plan_step_missing");
        resize_win(740, 540);
        reveal_focus_ = true;
        render(true);
        scroll_y_ = scroll_target_;
        settle_and_snap(L"21d_plan_small", /*reset_scroll=*/false);
        resize_win(1060, 700);
        plan_cover_ = true;
        resize_win(GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
        settle_and_snap(L"21e_plan_full_screen");
        resize_win(1060, 700);
        days_off_.left = 0;
        settle_and_snap(L"21f_plan_no_days_off");
        plan_cover_ = false;
        resize_win(1060, 700);
        close_plan();

        db_.set_day_off(sched_.day_bucket(now_epoch()), true);
        settings_.off_duty = true;
        reload_cache();
        settle_and_snap(L"20c_today_day_off");
        open_modal(ModalKind::QuitLucent);
        settle_and_snap(L"19h_modal_quit_day_off");
        close_modal();
        db_.set_day_off(sched_.day_bucket(now_epoch()), false);
        settings_.off_duty = false;
        reload_cache();
        open_modal(ModalKind::QuitLucent);
        settle_and_snap(L"19h2_modal_quit");
        {
            const AppSettings before = settings_;
            const DaysOff balance = days_off_;
            count_hour_quit(settings_, sched_.day_bucket(now_epoch()));
            count_hour_quit(settings_, sched_.day_bucket(now_epoch()));
            days_off_.left = 0;
            settle_and_snap(L"19h3_modal_quit_none_left");
            settings_ = before;
            days_off_ = balance;
        }
        close_modal();
        days_off_.work_sec_today = 0;
        const ActiveSession at_work = std::exchange(sched_.session(), ActiveSession{});
        open_modal(ModalKind::ShutdownRitual);
        settle_and_snap(L"19e2_modal_park_costs_day");
        days_off_.left = 0;
        settle_and_snap(L"19e3_modal_park_no_days_off");
        close_modal();
        sched_.session() = at_work;

        const auto snap_card = [&](const wchar_t* name) {
            DwmFlush();
            Sleep(80);
            const float sc = reminder_win_.dpi_scale();
            const D2D1_RECT_F p = reminder_win_.panel_rect_dip();
            reminder_win_.save_last_frame_png(out_dir + L"\\" + name + L".png",
                RECT{static_cast<LONG>(p.left * sc) - 10, static_cast<LONG>(p.top * sc) - 10, static_cast<LONG>(p.right * sc) + 10, static_cast<LONG>(p.bottom * sc) + 10});
            reminder_win_.hide_reminder(/*immediate=*/true);
        };
        prompt_what_next(); snap_card(L"22_prompt_next");
        prompt_due(planner_.waiting(now_epoch())); snap_card(L"22f_prompt_due");
        {
            ReminderEvent e{};
            e.title = "Anki"; e.tiny_action = "One card"; e.is_habit = true; e.fire_epoch_s = local_epoch_at(local_day_of(now_epoch()) - 1, 21 * 60);
            missed_ = {e, e, e, e, e};
            missed_[1].title = "Lab report"; missed_[2].title = "Laundry";
            prompt_missed(); snap_card(L"22g_prompt_missed");
            const bool waits = missed_.size() == 5;
            prompt_missed();
            reminder_win_.press(2);
            std::ofstream{std::filesystem::path(out_dir + L"\\qa_missed_check.txt")} << "missed_stay_until_answered=" << (waits && missed_.empty() ? "true" : "false") << "\n";
        }
        for (int i = 0; i < 50 * 60; ++i) time_check_.on_time(i, 1, TimeCheck::Doing::Using, "youtube.com");
        prompt_start_something(false); snap_card(L"22b_prompt_time_check");
        {   // Two hours of sleep: the card about the time before goes, the count starts over, and a break is not told hours late
            const ActiveSession at_rest = std::exchange(sched_.session(), ActiveSession{});
            const std::string planned = std::exchange(settings_.plan_day, sched_.day_bucket(now_epoch()));
            const auto kept = std::exchange(missed_, {});
            due_checked_min_ = now_epoch() / 60;
            for (int i = 0; i < 50 * 60; ++i) time_check_.on_time(i, 1, TimeCheck::Doing::Using, "youtube.com");
            prompt_start_something(false);
            offer_prompts(now_epoch(), 0, 7200, /*asleep=*/true);
            const bool dropped = !reminder_win_.is_visible() && time_check_.used_sec() == 0 && !time_check_due_;
            break_until_s_ = now_epoch() - 3600;
            offer_prompts(now_epoch(), 0);
            const bool forgotten = !reminder_win_.is_visible() && break_until_s_ == 0;
            break_until_s_ = now_epoch() - 60;
            offer_prompts(now_epoch(), 0);
            const bool told = reminder_win_.is_visible() && reminder_win_.card().kind == "break";
            reminder_win_.hide_reminder(/*immediate=*/true);
            std::ofstream{std::filesystem::path(out_dir + L"\\qa_sleep_check.txt")} << "time_check_starts_over=" << (dropped ? "true" : "false")
                << "\nold_break_forgotten=" << (forgotten ? "true" : "false") << "\nrecent_break_told=" << (told ? "true" : "false") << "\n";
            sched_.session() = at_rest;
            settings_.plan_day = planned;
            missed_ = kept;
        }
        prompt_start_something(true); snap_card(L"22c_prompt_break_over");
        sched_.session() = running;
        prompt_block_end(); snap_card(L"22d_prompt_time_up");
        sched_.session().tiny_mode = true;
        prompt_block_end(); snap_card(L"22h_prompt_five_minutes_up");
        sched_.session().tiny_mode = running.tiny_mode;
        {   // A block and a habit come due while a strict block runs; Start Now, waiting for its end, and a block over since yesterday
            const auto check = [&](const char* name, bool ok) { std::ofstream{std::filesystem::path(out_dir + L"\\qa_busy_check.txt"), std::ios::app} << name << "=" << (ok ? "true" : "false") << "\n"; };
            const int64_t now_s = now_epoch();
            const ActiveSession before = sched_.session();
            sched_.session().strictness = Strictness::L3_Lockdown;
            sched_.session().remaining_seconds = 1440;
            sched_.session().running = true;
            ReminderEvent h{};
            h.id = "qa_rh"; h.source_id = "qa_habit"; h.is_habit = true; h.title = "Drink water"; h.tiny_action = "One glass"; h.duration_minutes = 5; h.trigger_reason = "11:30"; h.fire_epoch_s = now_s;
            dispatch_reminders({h});
            check("habit_card_offers_to_wait", reminder_win_.is_visible() && reminder_win_.card().buttons.front() == L"After This Block");
            snap_card(L"22i_reminder_busy_habit");
            handle_reminder_action(h, ReminderAction::StartNow);
            check("habit_holds_the_block", sched_.held() && sched_.session().title == "Drink water" && session_is_locked(sched_.guarded()));
            page_ = NavPage::Today;
            settle_and_snap(L"20h_today_block_on_hold");
            finish_block(true);
            check("block_goes_on", !sched_.held() && sched_.session().title == before.title && sched_.session().running && sched_.session().remaining_seconds == 1440);
            handle_reminder_action(h, ReminderAction::AfterThis);
            check("waits_for_the_end", after_this_.size() == 1 && sched_.session().title == before.title);
            sched_.session().remaining_seconds = 1;
            sched_.tick(1, now_s);
            sched_.session().ended_epoch_s = now_s - 86400;
            prompt_block_end(); snap_card(L"22j_prompt_time_up_yesterday");
            const std::string task = sched_.session().task_id;
            finish_block(false);
            offer_prompts(now_s, 0);
            check("starts_after_the_end", after_this_.empty() && sched_.session().title == "Drink water" && !sched_.held());
            sched_.stop_all(now_s, false);
            reminder_win_.hide_reminder(/*immediate=*/true);
            ask_next_ = false;
            if (!task.empty()) db_.set_active_task(task);
            sched_.session() = before;
            ReminderEvent t = h;
            t.id = "qa_rt"; t.source_id.clear(); t.is_habit = false; t.title = "Team meeting"; t.tiny_action = "Join the call"; t.strictness = Strictness::L2_Focused; t.trigger_reason = "11:00"; t.fire_epoch_s = now_s - 720;
            sched_.session().strictness = Strictness::L2_Focused;
            sched_.session().remaining_seconds = 1440;
            sched_.session().running = true;
            dispatch_reminders({t}); snap_card(L"22k_reminder_busy_block");
            sched_.session() = before;
            reload_cache();
        }
        // The time of a pause is over: the card, and that it stays in front
        sched_.session().running = false;
        prompt_paused();
        {
            WNDCLASSW wc{};
            wc.lpfnWndProc = DefWindowProcW;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"LucentQaOther";
            RegisterClassW(&wc);
            const HWND other = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP, 60, 60, 300, 200, nullptr, nullptr, wc.hInstance, nullptr);
            const HWND card = reminder_win_.hwnd();
            const auto in_front = [&]() {
                for (HWND w = GetWindow(card, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV)) if (w == other || w == hwnd_) return false;
                return true;
            };
            const auto comes_back = [&]() {
                for (int i = 0; i < 80 && !in_front(); ++i) {
                    MSG m{};
                    while (PeekMessageW(&m, card, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
                    Sleep(20);
                }
                return in_front();
            };
            constexpr UINT kFlags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
            SetWindowPos(other, HWND_TOPMOST, 0, 0, 0, 0, kFlags | SWP_SHOWWINDOW);
            const bool was_covered = !in_front(), over_topmost = comes_back();
            SetWindowPos(card, HWND_BOTTOM, 0, 0, 0, 0, kFlags); // as "Show desktop" leaves it
            const bool was_behind = !in_front(), from_behind = comes_back();
            DestroyWindow(other);
            std::ofstream rep{std::filesystem::path(out_dir + L"\\qa_card_front_check.txt")};
            rep << "card_covered_then_in_front=" << (was_covered && over_topmost ? "true" : "false") << "\n"
                << "card_behind_then_in_front=" << (was_behind && from_behind ? "true" : "false") << "\n";
        }
        snap_card(L"22e_prompt_paused");
        {   // Pausing from start to end: its time runs out, the card asks, Resume goes on, and the next pause has to wait
            sched_.session() = running;
            sched_.session().running = true;
            pause_for(15);
            const bool open = session_on_pause(sched_.session()) && !session_guards(sched_.session());
            offer_prompts(now_epoch(), 0);
            const bool quiet = !reminder_win_.is_visible();
            sched_.tick(900, now_epoch());
            offer_prompts(now_epoch(), 0);
            const bool asks = reminder_win_.is_visible() && reminder_win_.card().kind == "paused" && session_guards(sched_.session());
            reminder_win_.press(0);
            const bool goes_on = sched_.session().running && !reminder_win_.is_visible();
            pause_for(5);
            const bool waits = sched_.session().running && pause_state(sched_.session()).wait_sec > 890;
            std::ofstream rep{std::filesystem::path(out_dir + L"\\qa_pause_check.txt")};
            rep << "pause_opens_and_is_quiet=" << (open && quiet ? "true" : "false") << "\n"
                << "pause_over_asks_and_blocks=" << (asks ? "true" : "false") << "\n"
                << "resume_goes_on_next_pause_waits=" << (goes_on && waits ? "true" : "false") << "\n";
            close_modal();
            {   // A Gentle block pauses without a note, a count, a wait or an end
                const ActiveSession strict = sched_.session();
                sched_.session().strictness = Strictness::L1_Gentle;
                sched_.session().running = true;
                sched_.session().pause_wait_sec = 0;
                toast_until_ms_ = 0; toast_msg_.clear();
                open_pause();
                in_pause_note_.clear();
                settle_and_snap(L"11i3_modal_pause_gentle");
                submit_active_modal();
                const bool endless = modal_ == ModalKind::None && session_on_pause(sched_.session()) && sched_.session().pause_left_sec == kOpenPauseSec;
                sched_.tick(7200, now_epoch());
                offer_prompts(now_epoch(), 0);
                const bool silent = !reminder_win_.is_visible();
                sched_.resume();
                pause_for(60);
                const bool again = session_on_pause(sched_.session()) && sched_.session().pause_left_sec == 3600;
                sched_.tick(3600, now_epoch());
                offer_prompts(now_epoch(), 0);
                const bool asked = reminder_win_.is_visible() && reminder_win_.card().kind == "paused";
                reminder_win_.press(0);
                rep << "gentle_pause_has_no_end=" << (endless && silent ? "true" : "false") << "\n"
                    << "gentle_pauses_again_at_once=" << (again && asked && sched_.session().running ? "true" : "false") << "\n";
                page_ = NavPage::Today;
                settle_and_snap(L"11i4_today_gentle");
                sched_.session() = strict;
            }
            pause_for(5); // told why not
            settle_and_snap(L"11i2_today_pause_waits");
            reminder_win_.hide_reminder(/*immediate=*/true);
            toast_until_ms_ = 0; toast_msg_.clear();
        }
        sched_.session() = running;
        time_check_.reset();
        for (const auto& id : {a, b, c}) db_.delete_shelf_item(id);
        db_.delete_task("qa_yday");
        reload_cache();
    }
    shutdown_show_sugg_ = false;
    open_modal(ModalKind::ShutdownRitual);
    settle_and_snap(L"19e_modal_park_close");
    if (!category_rules_.empty()) { // with something it allows, then Categories as it is afterwards
        for (auto& r : category_rules_) r.allow_off_duty = r.name == "Discord" || r.name == "Reddit";
        settle_and_snap(L"19e4_modal_park_allows");
        close_modal();
        settings_.off_duty = true;
        page_ = NavPage::Stats;
        stats_mode_ = 2;
        category_limited_ = true;
        refresh_category_view();
        settle_and_snap(L"14e_stats_categories_off_duty");
        category_limited_ = false;
        settings_.off_duty = false;
        category_rules_ = db_.list_category_rules();
        refresh_category_view();
    }
    open_modal(ModalKind::EmergencyExit);
    settle_and_snap(L"19f_modal_exit_utility");
    exit_tab_ = 1;
    settle_and_snap(L"19g_modal_exit_full");
    focused_field_ = TextFieldId::ExitReason;
    on_key_down(VK_RETURN); // without a reason: told what is missing
    settle_and_snap(L"19g2_modal_exit_no_reason");
    close_modal();

    // Capture the real 8x downscale + 4px Gaussian (~32px) blurred Guard Shield over the app window!
    {
        page_ = NavPage::Stats;
        render(true);
        DwmFlush();
        Sleep(80);
        const auto snap_overlay = [&](const wchar_t* name) {
            DwmFlush();
            Sleep(80);
            guard_overlay_.save_last_frame_png(out_dir + L"\\" + name + L".png",
                RECT{0, 0, guard_overlay_.last_frame_width(), guard_overlay_.last_frame_height()});
            guard_overlay_.dismiss(/*immediate=*/true);
        };

        // Every card's text comes from the engine, exactly as live enforcement builds it
        ActiveSession qa_idle{};
        ActiveSession qa_focus{};
        qa_focus.active = true; qa_focus.running = true; qa_focus.title = "Study Physics, Ch.4 Dynamics";
        qa_focus.bucket = LifeBucket::Work; qa_focus.strictness = Strictness::L2_Focused;

        GuardDecision always{};
        always.verdict = GuardVerdict::Block; always.source = "quota"; always.quota_limit_sec = 0;
        GuardShieldEvent gsev{};
        gsev.blocked_hwnd = hwnd_;
        gsev.app_exe = "Discord.exe";
        gsev.target_label = "Discord";
        gsev.prompt = GuardEngine::block_prompt(always, "Discord", qa_idle, 0, "Sound is muted.");
        gsev.allow_once_enabled = false;
        gsev.appeal_enabled = true;
        gsev.audio_muted = true;
        guard_overlay_.show_shield(gsev, /*immediate_anim=*/true);
        snap_overlay(L"14c_guard_blur_overlay");

        // Tier 3 unreachable during a Focused block: offline shield
        GuardDecision offline{};
        offline.verdict = GuardVerdict::Block; offline.source = "offline";
        offline.reason = "Offline \xE2\x80\x94 blocked until Gemini is reachable";
        GuardShieldEvent oev = gsev;
        oev.prompt = GuardEngine::block_prompt(offline, "Discord", qa_focus, 0, "");
        guard_overlay_.show_shield(oev, /*immediate_anim=*/true);
        snap_overlay(L"14e_guard_offline_overlay");

        // Uncertain Tier 3 result: blocked by default, appeal offered
        GuardDecision unclear = offline;
        unclear.source = "cache";
        unclear.reason = "Unclear if this is on task (55%)";
        GuardShieldEvent uev = oev;
        uev.prompt = GuardEngine::block_prompt(unclear, "Discord", qa_focus, 0, "");
        guard_overlay_.show_shield(uev, /*immediate_anim=*/true);
        snap_overlay(L"14f_guard_uncertain_overlay");

        // Usage check-in at 20 of 60 minutes (every 10), then the limit it leads to
        CategoryRule qa_disc{};
        qa_disc.id = "qa_gd"; qa_disc.name = "Discord"; qa_disc.rules.exe = "Discord.exe";
        qa_disc.daily_limit_sec = 3600; qa_disc.checkin_every_sec = 600;
        GuardShieldEvent cev{};
        cev.blocked_hwnd = hwnd_;
        cev.app_exe = "Discord.exe";
        cev.target_label = "Discord";
        cev.prompt = GuardEngine::checkin_prompt(qa_disc, 1200);
        cev.service_id = qa_disc.id;
        cev.checkin_mark = 2;
        guard_overlay_.show_shield(cev, /*immediate_anim=*/true);
        snap_overlay(L"14g_guard_checkin_overlay");

        GuardDecision reached{};
        reached.verdict = GuardVerdict::Block; reached.source = "quota";
        reached.quota_used_sec = 3600; reached.quota_limit_sec = 3600;
        GuardShieldEvent lev = gsev;
        lev.prompt = GuardEngine::block_prompt(reached, "Discord", qa_idle, 600, "Sound is muted.");
        guard_overlay_.show_shield(lev, /*immediate_anim=*/true);
        snap_overlay(L"14h_guard_limit_overlay");

        // The same limit reached in another app through a title rule: the card says so
        GuardDecision by_title = reached;
        by_title.service_match = RuleMatch{MatchKind::Title, "Discord"};
        GuardShieldEvent tev = gsev;
        tev.app_exe = "alacritty.exe";
        tev.prompt = GuardEngine::block_prompt(by_title, "Discord", qa_idle, 600, "");
        guard_overlay_.show_shield(tev, /*immediate_anim=*/true);
        snap_overlay(L"14i_guard_limit_by_title_overlay");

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
        appeal_always_ = true;
        settle_and_snap(L"14d2_modal_guard_appeal_always");
        appeal_feedback_ = L"Allowed once, until this block ends. A voice call helps today, but physics does not need Discord every time.";
        appeal_feedback_ok_ = appeal_done_ = true;
        settle_and_snap(L"14d3_modal_guard_appeal_only_once");
        appeal_done_ = false;
        close_modal();
    }

    page_ = NavPage::Stats; stats_mode_ = 0; stats_range_ = 1; // 7 Days Progress tab
    refresh_progress_summary();
    settle_and_snap(L"18a_stats_progress");

    scroll_y_ = 480.0f; scroll_target_ = 480.0f;
    settle_and_snap(L"18e_stats_progress_lower", /*reset_scroll=*/false);
    stats_range_ = 2;
    refresh_progress_summary();
    settle_and_snap(L"18e2_stats_progress_30_days");
    stats_range_ = 1;
    refresh_progress_summary();
    scroll_y_ = 0.0f; scroll_target_ = 0.0f;

    open_modal(ModalKind::ProgressGoals);
    settle_and_snap(L"18f_modal_progress_goals");
    close_modal();

    stats_mode_ = 1; stats_range_ = 0; // Today Activity tab
    refresh_activity_summary();
    settle_and_snap(L"18_stats_activity");

    scroll_y_ = 320.0f; scroll_target_ = 320.0f;
    settle_and_snap(L"18b_stats_activity_apps", /*reset_scroll=*/false);
    scroll_y_ = scroll_target_ = std::max(0.0f, content_height_ - viewport_height_);
    settle_and_snap(L"18b2_stats_activity_blocked", /*reset_scroll=*/false);
    scroll_y_ = 0.0f; scroll_target_ = 0.0f;

    // Categories: the list, a search, a filter with nothing in it, and a rule added from the list
    stats_mode_ = 2;
    refresh_category_usage();
    settle_and_snap(L"18c_stats_categories");
    scroll_y_ = 420.0f; scroll_target_ = 420.0f;
    settle_and_snap(L"18c2_stats_categories_lower", /*reset_scroll=*/false);
    scroll_y_ = 0.0f; scroll_target_ = 0.0f;
    in_category_search_ = L"reddit"; refresh_category_view();
    settle_and_snap(L"18c3_stats_categories_search");
    in_category_search_.clear(); category_bucket_ = 2; category_limited_ = true; refresh_category_view();
    settle_and_snap(L"18c4_stats_categories_none");
    show_category_rules();
    if (!category_view_.uncategorized.empty()) {
        const auto item = category_view_.uncategorized.front();
        categorize_activity(item, 1);
        settle_and_snap(L"18c5_stats_categories_added");
        perform_undo();
    }
    for (const auto& r : category_rules_) {
        if (r.name != "Social feeds") continue;
        open_edit_category_rule(r);
        break;
    }
    settle_and_snap(L"18c6_modal_edit_rule");
    close_modal();
    // A long pattern wraps, so all of it can be read; the cursor goes anywhere in it
    for (const auto& r : category_rules_) {
        if (r.name != "Documents and notes") continue;
        open_edit_category_rule(r);
        break;
    }
    render(true);
    focused_field_ = TextFieldId::RuleUrl;
    on_key_down(VK_HOME);
    for (int i = 0; i < 30; ++i) on_key_down(VK_RIGHT);
    settle_and_snap(L"18c7_modal_long_pattern_cursor");
    {
        std::ofstream rep{std::filesystem::path(out_dir + L"\\qa_text_check.txt")};
        std::wstring& url = in_rules_[4];
        const std::wstring before = url;
        const size_t at = edit_state().caret;
        on_char(L'Z');
        rep << "typed_at_cursor=" << ((url.size() == before.size() + 1 && url[at] == L'Z') ? "true" : "false") << "\n";
        on_key_down(VK_BACK);
        rep << "backspace_at_cursor=" << (url == before && edit_state().caret == at ? "true" : "false") << "\n";
        render(true);
        // A click lands where the cursor is drawn, on the first wrapped line and on the last
        const auto click_at = [&](size_t pos) {
            const auto& fl = field_layouts_[static_cast<int>(TextFieldId::RuleUrl)];
            float cx = 0.0f, cy = 0.0f;
            DWRITE_HIT_TEST_METRICS m{};
            fl.layout->HitTestTextPosition(static_cast<UINT32>(pos), FALSE, &cx, &cy, &m);
            last_click_ms_ = 0;
            on_mouse_down(fl.x + cx + 1.0f, fl.y + cy + m.height * 0.5f);
            on_mouse_up(fl.x + cx + 1.0f, fl.y + cy + m.height * 0.5f);
            return edit_state().caret == pos;
        };
        rep << "click_first_line=" << (click_at(12) ? "true" : "false") << "\n";
        rep << "click_last_line=" << (click_at(before.size() - 5) ? "true" : "false") << "\n";
        on_key_down(VK_UP);
        rep << "up_moves_a_line=" << (edit_state().caret < before.size() - 20 ? "true" : "false") << "\n";
        on_key_down(VK_END);
        const size_t line_end = edit_state().caret;
        on_key_down(VK_HOME);
        rep << "home_end_stay_on_line=" << (edit_state().caret < line_end && line_end < before.size() ? "true" : "false") << "\n";
        // Drag to select, then type over it
        render(true);
        const auto& fl = field_layouts_[static_cast<int>(TextFieldId::RuleUrl)];
        last_click_ms_ = 0;
        on_mouse_down(fl.x + 1.0f, fl.y + 6.0f);
        on_mouse_move(fl.x + 80.0f, fl.y + 6.0f);
        on_mouse_up(fl.x + 80.0f, fl.y + 6.0f);
        const size_t picked = text_edit::selected(edit_state(), url).size();
        settle_and_snap(L"18c8_modal_text_selected");
        on_char(L'Q');
        rep << "typing_replaces_selection=" << (picked > 3 && url.size() == before.size() - picked + 1 && url[0] == L'Q' ? "true" : "false") << "\n";
        url = before;
    }
    close_modal();
    // A custom limit, typed
    if (!category_rules_.empty()) {
        open_edit_category_rule(category_rules_.back());
        render(true);
        on_mouse_wheel(-4000);
        modal_scroll_y_ = modal_scroll_target_;
        render(true);
        for (const auto& b : buttons_) { // 15 min: its fields open and scroll into view
            if (b.hash != hash_cstr("clm_2")) continue;
            const auto click = b.on_click;
            click();
            break;
        }
        render(true);
        {
            std::ofstream rep{std::filesystem::path(out_dir + L"\\qa_limit_check.txt")};
            rep << "limit_fields_scroll_into_view=" << (modal_scroll_target_ > modal_scroll_y_ + 40.0f ? "true" : "false") << "\n";
        }
        focused_field_ = TextFieldId::LimitMins;
        select_all_text();
        for (const wchar_t c : std::wstring(L"45")) on_char(c);
        render(true);
        on_mouse_wheel(-4000);
        modal_scroll_y_ = modal_scroll_target_;
        settle_and_snap(L"18c9_modal_custom_limit");
        close_modal();
    }

    // Combinations, and the programs in terminals
    {
        std::ofstream rep{std::filesystem::path(out_dir + L"\\qa_combine_check.txt")};
        const auto say = [&](const char* what, bool ok) { rep << what << "=" << (ok ? "true" : "false") << "\n"; };
        const auto no_toast = [&]() { toast_until_ms_ = 0; toast_msg_.clear(); };
        const auto press = [&](const char* id) {
            render(true);
            for (const auto& b : buttons_) if (b.hash == hash_cstr(id)) { const auto click = b.on_click; click(); return true; }
            return false;
        };
        const auto part = [](int i) { return static_cast<TextFieldId>(static_cast<int>(TextFieldId::RuleSet0) + i); };
        const std::vector<CategoryRule> before = category_rules_;
        const NavPage page = page_;
        const int mode = stats_mode_;
        page_ = NavPage::Stats;
        stats_mode_ = 2;
        const int64_t now_s = now_epoch();
        const std::string day = sched_.day_bucket(now_s);
        const auto event = [&](const char* app, const char* title, int64_t from, int64_t secs) {
            ActivityEvent ev{0, day, now_s - from, now_s - from + secs, app, title, "", "", "Uncategorized", LifeBucket::Rest, false};
            db_.upsert_activity_event(ev);
            return ev;
        };
        std::vector<ActivityEvent> events{event("javaw.exe", "Minecraft 1.21", 30000, 4800), event("javaw.exe", "Eclipse", 25000, 600),
                                          event("claude.exe in alacritty.exe", "Lucent", 24000, 7200), event("nvim.exe in alacritty.exe", "notes.md", 16000, 900)};

        open_modal(ModalKind::EditCategoryRule);
        in_cat_rule_name_ = L"Minecraft";
        rule_rows_ = 0b0001;
        rule_field_buffer(TextFieldId::RuleExe)->assign(L"MinecraftLauncher.exe");
        in_rule_sets_ = {{L"javaw.exe", L"", L"", L""}};
        settle_and_snap(L"23a_modal_combination_one_field");
        const bool refused = !rules_problem_.message.empty() && rules_problem_.set == 0;
        submit_active_modal();
        say("combination_needs_two", refused && modal_ == ModalKind::EditCategoryRule && focused_field_ == part(1));
        for (const wchar_t c : std::wstring(L"Minecraft")) on_char(c);
        say("combination_typed", in_rule_sets_[0][1] == L"Minecraft" && rule_fields_problem().message.empty());
        focused_field_ = TextFieldId::None;
        modal_submit_attempted_ = false;
        settle_and_snap(L"23b_modal_combination");
        say("combination_preview", rules_preview_.total_seconds == 4800 && rules_preview_.rows.size() == 1);
        modal_scroll_y_ = modal_scroll_target_ = std::max(0.0f, modal_content_h_ - modal_viewport_h_);
        modal_scroll_y_ = modal_scroll_target_ = std::min(modal_scroll_target_, 330.0f);
        settle_and_snap(L"23b2_modal_combination_preview", /*reset_scroll=*/false);
        submit_active_modal();
        no_toast();
        const auto saved = std::find_if(category_rules_.begin(), category_rules_.end(), [](const CategoryRule& r) { return r.name == "Minecraft"; });
        say("combination_saved", saved != category_rules_.end() && saved->rules.all.size() == 1 && saved->rules.all[0].title == "Minecraft" && saved->rules.exe == "MinecraftLauncher.exe");
        if (saved != category_rules_.end()) {
            const CategoryRule again = *saved;
            open_edit_category_rule(again);
            render(true);
            say("combination_opens", in_rule_sets_.size() == 1 && in_rule_sets_[0][0] == L"javaw.exe" && rule_fields() == again.rules);
            press("mr_s0");
            say("combination_removed", in_rule_sets_.empty());
            close_modal();
        }
        settle_and_snap(L"23c_categories_combination");

        // Claude Code in a terminal: a click on it makes the exception, beside the terminal's own rule
        CategoryRule term{};
        term.id = "qa_term"; term.name = "Terminal"; term.category = "System"; term.rules.exe = "alacritty.exe";
        for (const auto& r : before) if (r.rules.exe.find("alacritty.exe") != std::string::npos) db_.delete_category_rule(r.id);
        db_.upsert_category_rule(term);
        reclassify_and_refresh();
        stats_mode_ = 1;
        refresh_activity_summary();
        const auto cat = [&](const char* app) {
            const auto it = std::find_if(activity_summary_.top_apps.begin(), activity_summary_.top_apps.end(), [&](const ActivityItemTotal& t) { return t.label == app; });
            return it != activity_summary_.top_apps.end() ? it->category : std::string();
        };
        say("terminal_rule_is_the_default", cat("claude.exe in alacritty.exe") == "System");
        open_quick_categorize("claude.exe in alacritty.exe", false, "System", LifeBucket::Work);
        in_cat_name_ = L"Work";
        in_cat_rule_name_ = L"Claude Code";
        settle_and_snap(L"23d_modal_program_rule");
        submit_active_modal();
        no_toast();
        refresh_activity_summary();
        say("program_rule_is_the_exception", modal_ == ModalKind::None && cat("claude.exe in alacritty.exe") == "Work" && cat("nvim.exe in alacritty.exe") == "System");
        // A browser goes by its own rule in Top Apps, though most of its time here is on a site that is drift
        CategoryRule web{};
        web.id = "qa_web"; web.name = "Zen"; web.category = "Browsing"; web.bucket = LifeBucket::Fun; web.rules.exe = "zen.exe";
        db_.upsert_category_rule(web);
        events.push_back(ActivityEvent{0, day, now_s - 15000, now_s - 10200, "zen.exe", "Home / X", "x.com", "https://x.com/home", "", LifeBucket::Rest, false});
        db_.upsert_activity_event(events.back());
        events.push_back(event("zen.exe", "New Tab", 10200, 60));
        reclassify_and_refresh();
        refresh_activity_summary();
        const int64_t drift = activity_summary_.drift_seconds;
        const auto x = std::find_if(activity_summary_.top_domains.begin(), activity_summary_.top_domains.end(), [](const ActivityItemTotal& t) { return t.label == "x.com"; });
        say("browser_goes_by_its_own_rule", cat("zen.exe") == "Browsing" && drift >= 4800 && x != activity_summary_.top_domains.end() && x->category == "Mindless Drift");
        render(true);
        scroll_y_ = scroll_target_ = std::max(0.0f, content_height_ - viewport_height_);
        settle_and_snap(L"23e_top_apps_programs", /*reset_scroll=*/false);
        LiveWindowSnapshot live{};
        live.app_exe = "alacritty.exe"; live.program = "claude.exe"; live.window_title = "Lucent";
        last_target_ = live.target();
        stats_mode_ = 2;
        refresh_category_usage();
        settle_and_snap(L"23e2_categories_program_last_used");

        // Settings: which apps are terminals and shells
        qa_terminals_ = {{"alacritty.exe", {{"claude.exe", "pwsh.exe", 1}}}, {"alacritty.exe", {{"", "pwsh.exe", 0}}},
                         {"WindowsTerminal.exe", {{"claude.exe", "pwsh.exe", 1}, {"nvim.exe", "bash.exe", 1}, {"", "pwsh.exe", 0}}}};
        page_ = NavPage::Settings;
        render(true);
        scroll_y_ = scroll_target_ = std::max(0.0f, content_height_ - viewport_height_);
        settle_and_snap(L"23f_settings_terminals", /*reset_scroll=*/false);
        say("terminals_opens", press("st_term") && modal_ == ModalKind::Terminals);
        settle_and_snap(L"23g_modal_terminals", /*reset_scroll=*/false);
        say("terminals_start_with_alacritty", in_terminals_[0] == L"alacritty.exe" && terminal_rows_.size() == 2 && terminal_rows_[1].second == L"No program running");
        in_terminals_[0] = L"alacritty.exe, WindowsTerminal.exe";
        settle_and_snap(L"23g2_modal_terminals_tabs", /*reset_scroll=*/false);
        say("terminals_preview_follows", terminal_rows_.size() == 3 && terminal_rows_[2].second == L"claude.exe, nvim.exe, pwsh.exe");
        submit_active_modal();
        say("terminals_saved", modal_ == ModalKind::None && terminals_.due_s == 0 && terminals_.now.terminals == "alacritty.exe, WindowsTerminal.exe" && !terminal_names_.empty());
        open_modal(ModalKind::Terminals);
        in_terminals_[1] = L"pwsh";
        submit_active_modal();
        settle_and_snap(L"23g3_modal_terminals_bad_name", /*reset_scroll=*/false);
        say("terminals_bad_name_refused", modal_ == ModalKind::Terminals && focused_field_ == TextFieldId::TerminalShells);
        close_modal();
        // A limit on what runs there: taking the terminal out waits
        for (CategoryRule r : category_rules_) if (r.name == "Claude Code") { r.daily_limit_sec = 14400; db_.upsert_category_rule(r); }
        load_rules();
        open_modal(ModalKind::Terminals);
        in_terminals_[0] = L"WindowsTerminal.exe";
        settle_and_snap(L"23h_modal_terminals_limit", /*reset_scroll=*/false);
        submit_active_modal();
        no_toast();
        say("terminal_taken_out_later", terminals_.due_s > now_epoch() && terminals::lists_name(terminals_.now.terminals, "alacritty.exe") && terminals_.later.terminals == "WindowsTerminal.exe");
        settle_and_snap(L"23h2_settings_terminals_wait", /*reset_scroll=*/false);
        open_modal(ModalKind::Terminals);
        settle_and_snap(L"23h3_modal_terminals_waits", /*reset_scroll=*/false);
        close_modal();
        apply_waiting_changes(terminals_.due_s);
        say("terminals_start_when_due", terminals_.due_s == 0 && terminals_.now.terminals == "WindowsTerminal.exe");
        set_terminals({});
        qa_terminals_.reset();

        // As it was
        for (ActivityEvent& ev : events) { ev.end_epoch_s = ev.start_epoch_s; db_.upsert_activity_event(ev); }
        for (const auto& r : db_.list_category_rules()) if (std::none_of(before.begin(), before.end(), [&](const CategoryRule& b) { return b.id == r.id; })) db_.delete_category_rule(r.id);
        for (const auto& r : before) db_.upsert_category_rule(r);
        scroll_y_ = scroll_target_ = 0.0f;
        reclassify_and_refresh();
        page_ = page;
        stats_mode_ = mode;
        no_toast();
    }

    // A looser limit waits, a stricter one does not, and a second rule for the same thing is refused
    if (const auto at = std::find_if(category_rules_.begin(), category_rules_.end(), [](const CategoryRule& r) { return r.id == "qa_gd"; }); at != category_rules_.end()) {
        std::ofstream rep{std::filesystem::path(out_dir + L"\\qa_looser_check.txt")};
        const auto say = [&](const char* what, bool ok) { rep << what << "=" << (ok ? "true" : "false") << "\n"; };
        const auto now_rule = [&](const char* id) { return *std::find_if(category_rules_.begin(), category_rules_.end(), [&](const CategoryRule& r) { return r.id == id; }); };
        const auto to_bottom = [&]() { render(true); on_mouse_wheel(-4000); modal_scroll_y_ = modal_scroll_target_; };
        const auto no_toast = [&]() { toast_until_ms_ = 0; toast_msg_.clear(); };
        const auto press = [&](const char* id) {
            render(true);
            for (const auto& b : buttons_) if (b.hash == hash_cstr(id)) { const auto click = b.on_click; click(); return true; }
            return false;
        };
        const CategoryRule discord = *at;
        open_edit_category_rule(discord);
        comp_off_duty_ = true;
        in_limit_mins_ = L"90";
        to_bottom();
        settle_and_snap(L"18e_modal_looser_note");
        submit_active_modal();
        say("looser_waits", now_rule("qa_gd").daily_limit_sec == 3600 && !now_rule("qa_gd").allow_off_duty && waiting_change("qa_gd") && waiting_change("qa_gd")->to.daily_limit_sec == 5400);
        settle_and_snap(L"18e1_toast_looser");
        no_toast();
        open_edit_category_rule(now_rule("qa_gd"));
        say("dialog_shows_what_waits", in_limit_mins_ == L"90" && comp_off_duty_);
        settle_and_snap(L"18e2_modal_change_waits");
        say("change_taken_back", press("ce_keep") && !waiting_change("qa_gd") && in_limit_mins_ == L"60");
        in_limit_mins_ = L"30";
        submit_active_modal();
        say("stricter_at_once", now_rule("qa_gd").daily_limit_sec == 1800 && !waiting_change("qa_gd"));
        open_edit_category_rule(now_rule("qa_gd"));
        comp_limited_ = false;
        submit_active_modal();
        delete_category_rule(now_rule("qa_gi"));
        say("delete_waits", waiting_change("qa_gi") && waiting_change("qa_gi")->remove);
        no_toast();
        category_limited_ = true;
        refresh_category_view();
        settle_and_snap(L"18e3_categories_waiting");
        open_edit_category_rule(now_rule("qa_gi"));
        settle_and_snap(L"18e4_modal_delete_waits");
        close_modal();
        db_.clear_rule_change("qa_gi");
        apply_waiting_changes(now_epoch() + 3 * 86400);
        say("change_starts_when_due", !now_rule("qa_gd").has_limit() && now_rule("qa_gi").has_limit());
        db_.clear_rule_change("qa_gd");
        db_.upsert_category_rule(discord);
        category_limited_ = false;
        reclassify_and_refresh();
        no_toast();

        open_modal(ModalKind::EditCategoryRule);
        in_cat_rule_name_ = L"More chat";
        rule_field_buffer(TextFieldId::RuleExe)->assign(L"Discord.exe");
        submit_active_modal();
        render(true);
        say("second_rule_refused", modal_ == ModalKind::EditCategoryRule && dialog_err_.empty() == false);
        settle_and_snap(L"18e5_modal_second_rule");
        close_modal();

        const AppSettings before = settings_;
        const NavPage page = page_;
        page_ = NavPage::Settings;
        render(true);
        scroll_y_ = scroll_target_ = std::max(0.0f, content_height_ - viewport_height_);
        press("st_grd");
        press("st_act");
        say("switches_wait", settings_.guard_enforcement_enabled && settings_.guard_off_at > now_epoch() && settings_.activity_tracking_enabled && settings_.tracking_off_at > 0);
        settle_and_snap(L"18e6_settings_waiting", /*reset_scroll=*/false);
        press("st_act");
        say("switch_taken_back", settings_.activity_tracking_enabled && settings_.tracking_off_at == 0);
        const ActiveSession running = sched_.session();
        sched_.session() = ActiveSession{};
        apply_waiting_changes(settings_.guard_off_at - 1);
        const bool still = settings_.guard_enforcement_enabled;
        apply_waiting_changes(settings_.guard_off_at);
        say("switch_turns_off_when_due", still && !settings_.guard_enforcement_enabled && settings_.guard_off_at == 0);
        settings_ = before;
        scroll_y_ = scroll_target_ = 0.0f;

        // What counts without input
        page_ = NavPage::Settings;
        render(true);
        scroll_y_ = scroll_target_ = std::max(0.0f, content_height_ - viewport_height_);
        say("idle_opens", press("st_idle") && modal_ == ModalKind::CountIdle);
        settle_and_snap(L"18f_modal_idle_empty", /*reset_scroll=*/false);
        rule_field_buffer(TextFieldId::RuleExe)->assign(L"vlc.exe, blender.exe, Zoom.exe");
        submit_active_modal();
        say("idle_added_at_once", modal_ == ModalKind::None && count_idle_.due_s == 0 && count_idle_.matches(rule_match::activity_target("vlc.exe", "", "")));
        no_toast();
        settle_and_snap(L"18f1_settings_idle", /*reset_scroll=*/false);
        open_modal(ModalKind::CountIdle);
        rule_field_buffer(TextFieldId::RuleExe)->assign(L"blender.exe");
        settle_and_snap(L"18f2_modal_idle_take_out", /*reset_scroll=*/false);
        submit_active_modal();
        say("idle_taken_out_later", count_idle_.due_s > now_epoch() && count_idle_.matches(rule_match::activity_target("vlc.exe", "", "")));
        no_toast();
        settle_and_snap(L"18f3_settings_idle_waits", /*reset_scroll=*/false);
        open_modal(ModalKind::CountIdle);
        settle_and_snap(L"18f4_modal_idle_waits", /*reset_scroll=*/false);
        close_modal();
        apply_waiting_changes(count_idle_.due_s);
        say("idle_starts_when_due", count_idle_.due_s == 0 && !count_idle_.matches(rule_match::activity_target("vlc.exe", "", "")));
        open_modal(ModalKind::CountIdle);
        rule_field_buffer(TextFieldId::RuleExe)->assign(L"vlc");
        submit_active_modal();
        say("idle_bad_name_refused", modal_ == ModalKind::CountIdle);
        close_modal();
        set_count_idle({});
        scroll_y_ = scroll_target_ = 0.0f;

        // A day off goes back within 10 minutes only
        const std::string today = sched_.day_bucket(now_epoch());
        take_day_off();
        const int left = days_off_.left;
        resume_focus();
        say("day_off_given_back", days_off_.left == left + 1 && !days_off_.today);
        take_day_off();
        settings_.day_off_at -= 601;
        resume_focus();
        say("day_off_kept_later", days_off_.left == left && days_off_.today && !settings_.off_duty && !parking_costs_a_day());
        db_.set_day_off(today, false);
        sched_.session() = running;
        settings_ = before;
        persist_settings();
        page_ = page;
        reload_cache();
        no_toast();
        render(true);
    }

    open_quick_categorize("Discord.exe", /*is_site=*/false, "Fun", LifeBucket::Fun);
    settle_and_snap(L"18d_modal_categorize");
    close_modal();
    open_quick_categorize("x.com", /*is_site=*/true, "Mindless Drift", LifeBucket::Fun);
    settle_and_snap(L"18d2_modal_categorize_site");
    close_modal();

    ShowWindow(hwnd_, SW_SHOWMAXIMIZED);
    Sleep(260);
    RECT mrc{};
    GetClientRect(hwnd_, &mrc);
    resize_swapchain(static_cast<UINT>(std::max<LONG>(1, mrc.right - mrc.left)),
                     static_cast<UINT>(std::max<LONG>(1, mrc.bottom - mrc.top)));
    page_ = NavPage::Today; modal_ = ModalKind::None;
    settle_and_snap(L"15_today_maximized");
    page_ = NavPage::Schedule;
    settle_and_snap(L"15b_schedule_maximized");
    cal_select("qa_t1", local_day_of(now_epoch()), local_day_of(now_epoch()));
    settle_and_snap(L"15c_schedule_maximized_selected");
    cal_clear_selection();
    for (const auto& [view, name] : {std::pair{0, L"15e_day_maximized"}, std::pair{2, L"15f_month_maximized"}}) {
        cal_set_view(view);
        settle_and_snap(name);
    }
    cal_set_view(1);
    page_ = NavPage::Shelves;
    settle_and_snap(L"15g_shelves_maximized");
    page_ = NavPage::Settings;
    settle_and_snap(L"15h_settings_maximized");
    page_ = NavPage::Stats;
    for (const auto& [mode, name] : {std::pair{0, L"15i_progress_maximized"}, std::pair{1, L"15j_activity_maximized"}, std::pair{2, L"15k_categories_maximized"}, std::pair{3, L"15l_input_maximized"}}) {
        stats_mode_ = mode;
        settle_and_snap(name);
    }
    page_ = NavPage::Schedule;
    resize_win(740, 540);
    settle_and_snap(L"15d_schedule_small");

    // Capture Thermal Heatmaps (synthetic in isolated :memory: QA DB!) & Sightline Pill
    resize_win(1060, 700);
    page_ = NavPage::Stats;
    stats_mode_ = 3;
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
    settle_and_snap(L"16_heatmap_mouse");
    stats_tab_ = 0;

    sightline_.update_content(L"Study Physics, Ch.4 Dynamics", L"45:00", true, true);
    sightline_.set_visible(true, /*immediate=*/true);
    DwmFlush();
    Sleep(80);
    {
        const float psc = sightline_.dpi_scale();
        const D2D1_RECT_F pr_dip = sightline_.pill_rect_dip();
        const RECT crop{
            static_cast<LONG>(std::floor(pr_dip.left * psc)) - 8,
            static_cast<LONG>(std::floor(pr_dip.top * psc)) - 8,
            static_cast<LONG>(std::ceil(pr_dip.right * psc)) + 8,
            static_cast<LONG>(std::ceil(pr_dip.bottom * psc)) + 8};
        sightline_.save_last_frame_png(out_dir + L"\\08_sightline_pill.png", crop);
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
            const D2D1_RECT_F pr_dip = reminder_win_.panel_rect_dip();
            const RECT crop{
                static_cast<LONG>(std::floor(pr_dip.left * rscale)) - 10,
                static_cast<LONG>(std::floor(pr_dip.top * rscale)) - 10,
                static_cast<LONG>(std::ceil(pr_dip.right * rscale)) + 10,
                static_cast<LONG>(std::ceil(pr_dip.bottom * rscale)) + 10};
            reminder_win_.save_last_frame_png(out_dir + L"\\11_reminder_overlay.png", crop);
            // Actually simulate physical-pixel click on Button [1] ("Start 5 min")!
            if (rects.size() >= 3) {
                const int px = static_cast<int>(std::round(((rects[1].left + rects[1].right) * 0.5f) * rscale));
                const int py = static_cast<int>(std::round(((rects[1].top + rects[1].bottom) * 0.5f) * rscale));
                const LPARAM lpt = MAKELPARAM(px, py);
                SendMessageW(rh, WM_MOUSEMOVE, 0, lpt);
                SendMessageW(rh, WM_LBUTTONDOWN, MK_LBUTTON, lpt);
                SendMessageW(rh, WM_LBUTTONUP, 0, lpt);
                // The running Focused block is not replaced: it has to be ended first
                // Over a strict block it asks again, with what can be done about that block
                click_just5m_ok = session_is_strict(sched_.guarded())
                    ? reminder_win_.is_visible() && reminder_win_.card().buttons.front() == L"After This Block"
                    : !reminder_win_.is_visible() && sched_.session().active && sched_.session().tiny_mode;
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
