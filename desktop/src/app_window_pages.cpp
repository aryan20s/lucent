#include "app_window_internal.hpp"

#include <cstring>

namespace lucent::win {

using namespace lucent::ui::theme;
using namespace lucent::win::detail;
// ============================================================================
// PAGES 1..6 (KDE HIG Compliant Responsive Layout, Zero Allocations)
// ============================================================================

float AppWindow::draw_page_today(D2D1_RECT_F view, float y) {
    const float w = view.right - view.left;
    const auto& sess = sched_.session();

    const bool has_hero_actions = (sess.active || !settings_.off_duty);
    const float hero_h = has_hero_actions ? 164.0f : 124.0f;
    D2D1_RECT_F hero = D2D1::RectF(view.left, y, view.right, y + hero_h);
    draw_glass_card(hero);

    const float hl = hero.left + 20.0f;
    const float hr = hero.right - 20.0f;

    if (settings_.off_duty) {
        draw_pill(D2D1::RectF(hl, hero.top + 18.0f, hl + 88.0f, hero.top + 38.0f), L"Off-Duty", rgba(48, 208, 172, 0.22f), kAccentMint);
        draw_text(L"Off-Duty Mode", D2D1::RectF(hl, hero.top + 46.0f, hr - 124.0f, hero.top + 74.0f), fmt_h1_.Get(), kTextPrimary);
        draw_text(L"Remaining work is parked for tomorrow.", D2D1::RectF(hl, hero.top + 76.0f, hr, hero.top + 96.0f), fmt_small_.Get(), kTextSecondary);
        draw_button(D2D1::RectF(hr - 116.0f, hero.top + 18.0f, hr, hero.top + 46.0f), L"Resume Focus", "td_unoff", 0, [this]() {
            settings_.off_duty = false;
            persist_settings();
        });
    } else if (sess.active) {
        draw_pill(D2D1::RectF(hl, hero.top + 18.0f, hl + 84.0f, hero.top + 38.0f), strict_word(sess.strictness), rgba(84, 174, 255, 0.24f), kAccentCyan);
        std::string meta_s = bucket_label(sess.bucket);
        if (sess.tiny_mode) meta_s += " (5 min)";
        else if (!sess.running) meta_s += " (Paused)";
        draw_text(to_wide(meta_s), D2D1::RectF(hl + 94.0f, hero.top + 18.0f, hr - 178.0f, hero.top + 38.0f), fmt_mono_.Get(), kTextMuted);
        draw_text(to_wide(sess.title), D2D1::RectF(hl, hero.top + 46.0f, hr - 178.0f, hero.top + 74.0f), fmt_h1_.Get(), kTextPrimary);
        const std::wstring sub = to_wide(sess.tiny_action.empty() ? (sess.launch_target.empty() ? "Focus session in progress" : sess.launch_target) : ("First step: " + sess.tiny_action));
        draw_text(sub, D2D1::RectF(hl, hero.top + 76.0f, hr - 178.0f, hero.top + 96.0f), fmt_small_.Get(), kTextSecondary);

        draw_text(format_mmss(sess.remaining_seconds), D2D1::RectF(hr - 172.0f, hero.top + 14.0f, hr, hero.top + 54.0f), fmt_mono_big_.Get(), kTextPrimary);
        draw_button(D2D1::RectF(hr - 172.0f, hero.top + 60.0f, hr - 98.0f, hero.top + 86.0f), sess.running ? L"Pause" : L"Resume", "t_pr", 0, [this]() {
            if (sched_.session().running) sched_.pause();
            else sched_.resume();
            refresh_sightline();
        });
        draw_button(D2D1::RectF(hr - 92.0f, hero.top + 60.0f, hr, hero.top + 86.0f), L"Adjust…", "t_stuck", 0, [this]() { open_modal(ModalKind::BarrierTriage); });
    } else {
        draw_pill(D2D1::RectF(hl, hero.top + 18.0f, hl + 76.0f, hero.top + 38.0f), L"Ready", rgba(84, 174, 255, 0.20f), kAccentCyan);
        const auto nxt = sched_.next_scheduled_reminder(now_epoch());
        draw_text(tasks_.empty() ? L"Ready to Focus" : L"Free Time", D2D1::RectF(hl, hero.top + 46.0f, hr - 110.0f, hero.top + 74.0f), fmt_h1_.Get(), kTextPrimary);
        const std::wstring sub = nxt.has_value()
            ? to_wide("Next: " + nxt->title + " at " + nxt->trigger_reason)
            : L"Schedule a focus block or start a 25-minute session.";
        draw_text(sub, D2D1::RectF(hl, hero.top + 76.0f, hr, hero.top + 96.0f), fmt_small_.Get(), kTextSecondary);
    }

    D2D1_RECT_F prog = D2D1::RectF(hl, hero.top + 104.0f, hr, hero.top + 110.0f);
    brush_->SetColor(kWellBg);
    dc_->FillRoundedRectangle(D2D1::RoundedRect(prog, 3.0f, 3.0f), brush_.Get());
    if (prog_anim_ > 0.005f) {
        brush_->SetColor(settings_.off_duty ? kAccentMint : kAccentCyan);
        dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(prog.left, prog.top, prog.left + (prog.right - prog.left) * prog_anim_, prog.bottom), 3.0f, 3.0f), brush_.Get());
    }

    // Trailing (right-aligned) primary actions per KDE HIG — balanced directly under the timer/controls
    if (has_hero_actions) {
        const float by = hero.top + 122.0f;
        float rx = hr;
        auto place_right_btn = [&](float bw, const std::wstring& lbl, const char* id, int st, std::function<void()> fn) {
            draw_button(D2D1::RectF(rx - bw, by, rx, by + 30.0f), lbl, id, st, std::move(fn));
            rx -= (bw + kMediumSpacing);
        };

        if (sess.active) {
            if (!sess.launch_target.empty()) {
                place_right_btn(116.0f, L"Open Target", "t_launch", 1, [this]() {
                    if (!PlatformWin::launch_target(sched_.session().launch_target)) {
                        show_toast(L"Could not open target. Check the path or address.");
                    }
                });
            }
            place_right_btn(124.0f, L"Complete Block", "t_done", sess.launch_target.empty() ? 1 : 0, [this]() {
                sched_.complete_active(now_epoch(), settings_.daily_reset_hour);
                ++telemetry_.shipped_blocks_total;
                telemetry_dirty_ = true;
                persist_telemetry();
                reload_cache();
                auto after = sched_.fire_anchor_event(TriggerType::AfterBlock, now_epoch());
                if (!after.empty()) dispatch_reminders(after);
            });
        } else {
            place_right_btn(116.0f, L"New Block…", "t_newb", 1, [this]() { open_modal(ModalKind::NewBlock); });
            place_right_btn(112.0f, L"Start 25 min", "t_q25", 0, [this]() {
                sched_.start_ad_hoc("Focus Session", "Work on one small step", "", LifeBucket::Work,
                                    Strictness::L1_Gentle, 25, settings_.default_pad, false, now_epoch());
                refresh_sightline();
            });
        }
    }

    y = hero.bottom + kSectionSpacing;

    const auto picked = sched_.pick_free_time_suggestion(settings_.off_duty, 60, suggestion_idx_);
    const bool show_sugg_card = picked.has_value();
    const bool two_col = (w >= 780.0f && show_sugg_card);

    const int64_t now_s = now_epoch();
    const int today_wday = SchedulerEngine::local_wday(now_s);
    const std::string today_bucket = SqliteStore::compute_day_bucket(now_s, settings_.daily_reset_hour);
    std::vector<TaskBlock> todays_tasks;
    todays_tasks.reserve(tasks_.size());
    for (const auto& t : tasks_) {
        if (t.active || task_scheduled_on_wday(t, today_wday)) {
            todays_tasks.push_back(t);
        }
    }

    const float left_r = two_col ? (view.left + w * 0.58f - 8.0f) : view.right;
    const float blocks_h = todays_tasks.empty() ? 156.0f : (56.0f + static_cast<float>(todays_tasks.size()) * 48.0f);
    D2D1_RECT_F bc = D2D1::RectF(view.left, y, left_r, y + blocks_h);
    draw_glass_card(bc);
    draw_text(L"Today’s Blocks", D2D1::RectF(bc.left + 18.0f, bc.top + 14.0f, bc.right - 116.0f, bc.top + 38.0f), fmt_h2_.Get(), kTextPrimary);
    if (!todays_tasks.empty()) {
        draw_button(D2D1::RectF(bc.right - 108.0f, bc.top + 12.0f, bc.right - 16.0f, bc.top + 38.0f), L"New Block…", "td_addb", 0, [this]() { open_modal(ModalKind::NewBlock); });
    }

    if (todays_tasks.empty()) {
        draw_placeholder_message(
            D2D1::RectF(bc.left, bc.top + 42.0f, bc.right, bc.bottom - 8.0f),
            L"No blocks scheduled for today",
            L"Create a time block to receive an on-time reminder.",
            L"New Block…", "td_emp_add", [this]() { open_modal(ModalKind::NewBlock); });
    } else {
        float ty = bc.top + 48.0f;
        int row_idx = 0;
        for (const auto& t : todays_tasks) {
            const bool done_today = task_completed_for_day(t, today_bucket);
            D2D1_RECT_F rw = D2D1::RectF(bc.left + 14.0f, ty, bc.right - 14.0f, ty + 40.0f);
            if (t.active) {
                draw_glass_well(rw, true, kCornerRadius);
            } else if (row_idx % 2 == 1) {
                brush_->SetColor(kRowAltBg);
                dc_->FillRoundedRectangle(D2D1::RoundedRect(rw, kCornerRadius, kCornerRadius), brush_.Get());
            } else {
                draw_glass_well(rw, false, kCornerRadius);
            }
            D2D1_COLOR_F col = done_today ? kTextMuted : (t.active ? kTextPrimary : kTextSecondary);
            draw_text(to_wide(t.start_time), D2D1::RectF(rw.left + 12.0f, rw.top, rw.left + 58.0f, rw.bottom), fmt_mono_.Get(), kTextMuted);
            const float title_res = done_today ? 64.0f : (t.active ? 128.0f : 184.0f);
            draw_text(to_wide(t.title + (done_today ? " ✓" : "")), D2D1::RectF(rw.left + 62.0f, rw.top, rw.right - title_res, rw.bottom),
                      t.active ? fmt_body_bold_.Get() : fmt_body_.Get(), col);
            if (!done_today && t.active) {
                draw_pill(D2D1::RectF(rw.right - 120.0f, rw.top + 10.0f, rw.right - 64.0f, rw.bottom - 10.0f),
                          L"Active", rgba(84, 174, 255, 0.20f), kAccentCyan);
                draw_button_dyn(D2D1::RectF(rw.right - 56.0f, rw.top + 6.0f, rw.right - 8.0f, rw.bottom - 6.0f), L"Edit", "te_" + t.id, 0, [this, copy = t]() {
                    open_edit_task(copy);
                });
            } else if (!done_today) {
                draw_button_dyn(D2D1::RectF(rw.right - 178.0f, rw.top + 6.0f, rw.right - 132.0f, rw.bottom - 6.0f), L"Edit", "te_" + t.id, 0, [this, copy = t]() {
                    open_edit_task(copy);
                });
                draw_button_dyn(D2D1::RectF(rw.right - 126.0f, rw.top + 6.0f, rw.right - 72.0f, rw.bottom - 6.0f), L"5 min", "t5_" + t.id, 0, [this, tid = t.id, target = t.launch_target]() {
                    sched_.start_task(tid, true, now_epoch());
                    settings_.off_duty = false;
                    if (!target.empty()) PlatformWin::launch_target(target);
                    reload_cache();
                });
                draw_button_dyn(D2D1::RectF(rw.right - 66.0f, rw.top + 6.0f, rw.right - 8.0f, rw.bottom - 6.0f), L"Start", "tg_" + t.id, 0, [this, tid = t.id, target = t.launch_target]() {
                    sched_.start_task(tid, false, now_epoch());
                    settings_.off_duty = false;
                    if (!target.empty()) PlatformWin::launch_target(target);
                    reload_cache();
                });
            } else {
                draw_button_dyn(D2D1::RectF(rw.right - 56.0f, rw.top + 6.0f, rw.right - 8.0f, rw.bottom - 6.0f), L"Edit", "te_" + t.id, 0, [this, copy = t]() {
                    open_edit_task(copy);
                });
            }
            ty += 48.0f;
            ++row_idx;
        }
    }

    float max_y = bc.bottom;

    if (show_sugg_card) {
        const float sx_l = two_col ? (left_r + kSectionSpacing) : view.left;
        const float sy_t = two_col ? y : (bc.bottom + kSectionSpacing);
        const float sug_h = suggestion_hidden_ ? 92.0f : 148.0f;
        D2D1_RECT_F sc = D2D1::RectF(sx_l, sy_t, view.right, sy_t + sug_h);
        draw_glass_card(sc);
        if (suggestion_hidden_) {
            draw_text(L"Free Time", D2D1::RectF(sc.left + 18.0f, sc.top + 16.0f, sc.right - 18.0f, sc.top + 38.0f), fmt_h2_.Get(), kAccentMint);
            draw_button(D2D1::RectF(sc.left + 18.0f, sc.top + 48.0f, sc.left + 156.0f, sc.top + 78.0f), L"Show Suggestion", "sg_sh", 0, [this]() { suggestion_hidden_ = false; });
        } else {
            const auto& item = *picked;
            draw_text(settings_.off_duty ? L"Optional Activity" : L"Free-Time Suggestion",
                      D2D1::RectF(sc.left + 18.0f, sc.top + 14.0f, sc.right - 84.0f, sc.top + 32.0f), fmt_small_.Get(), kAccentAmber);
            draw_text(to_wide(std::to_string(item.est_minutes) + " min"),
                      D2D1::RectF(sc.right - 84.0f, sc.top + 14.0f, sc.right - 18.0f, sc.top + 32.0f), fmt_mono_right_.Get(), kTextMuted);
            if (!item.progress_cursor.empty()) {
                const float pw = std::clamp(static_cast<float>(item.progress_cursor.size()) * 7.2f + 18.0f, 48.0f, 92.0f);
                draw_text(to_wide(item.title), D2D1::RectF(sc.left + 18.0f, sc.top + 36.0f, sc.right - pw - 26.0f, sc.top + 62.0f), fmt_h2_.Get(), kTextPrimary);
                draw_pill(D2D1::RectF(sc.right - pw - 18.0f, sc.top + 39.0f, sc.right - 18.0f, sc.top + 59.0f),
                          to_wide(item.progress_cursor), rgba(84, 174, 255, 0.16f), kAccentCyan);
            } else {
                draw_text(to_wide(item.title), D2D1::RectF(sc.left + 18.0f, sc.top + 36.0f, sc.right - 18.0f, sc.top + 62.0f), fmt_h2_.Get(), kTextPrimary);
            }
            if (!item.tiny_action.empty()) {
                draw_text(to_wide(item.tiny_action),
                          D2D1::RectF(sc.left + 18.0f, sc.top + 64.0f, sc.right - 18.0f, sc.top + 84.0f), fmt_small_.Get(), kTextMuted);
            }

            const float sby = sc.bottom - 44.0f;
            float sbx = sc.left + 18.0f;
            draw_button(D2D1::RectF(sbx, sby, sbx + 78.0f, sby + 30.0f), L"Open", "sg_go", 0, [this, item]() {
                const LifeBucket bkt = (item.kind == ShelfKind::Pending) ? LifeBucket::Work
                    : (item.kind == ShelfKind::Hobby ? LifeBucket::Hobby : LifeBucket::Fun);
                sched_.start_ad_hoc(item.title, item.tiny_action, item.launch_target, bkt,
                                    Strictness::L1_Gentle, item.est_minutes, settings_.default_pad, false, now_epoch(), "shelf");
                if (!item.launch_target.empty()) PlatformWin::launch_target(item.launch_target);
                refresh_sightline();
            }); sbx += 84.0f;
            draw_button(D2D1::RectF(sbx, sby, sbx + 58.0f, sby + 30.0f), L"5 min", "sg_5", 0, [this, item]() {
                const LifeBucket bkt = (item.kind == ShelfKind::Pending) ? LifeBucket::Work
                    : (item.kind == ShelfKind::Hobby ? LifeBucket::Hobby : LifeBucket::Fun);
                sched_.start_ad_hoc(item.title, item.tiny_action, item.launch_target, bkt,
                                    Strictness::L1_Gentle, 5, settings_.default_pad, true, now_epoch(), "shelf");
                if (!item.launch_target.empty()) PlatformWin::launch_target(item.launch_target);
                refresh_sightline();
            }); sbx += 64.0f;
            draw_button(D2D1::RectF(sbx, sby, sbx + 36.0f, sby + 30.0f), L"↻", "sg_nx", 0, [this]() { ++suggestion_idx_; });
            draw_button(D2D1::RectF(sc.right - 84.0f, sby, sc.right - 16.0f, sby + 30.0f), L"Hide", "sg_no", 0, [this]() { suggestion_hidden_ = true; });
        }
        max_y = std::max(max_y, sc.bottom);
    }

    return max_y + 8.0f;
}

float AppWindow::draw_page_schedule(D2D1_RECT_F view, float y) {
    draw_text(L"Schedule & Habits", D2D1::RectF(view.left, y, view.right - 236.0f, y + 34.0f), fmt_h1_.Get(), kTextPrimary);
    draw_button(D2D1::RectF(view.right - 228.0f, y + 2.0f, view.right - 118.0f, y + 34.0f), L"New Habit…", "sc_nh", 0, [this]() { open_modal(ModalKind::NewHabit); });
    draw_button(D2D1::RectF(view.right - 110.0f, y + 2.0f, view.right, y + 34.0f), L"New Block…", "sc_nb", 1, [this]() { open_modal(ModalKind::NewBlock); });
    y += 48.0f;

    const float blocks_h = tasks_.empty() ? 156.0f : (54.0f + static_cast<float>(tasks_.size()) * 58.0f);
    D2D1_RECT_F bc = D2D1::RectF(view.left, y, view.right, y + blocks_h);
    draw_glass_card(bc);
    draw_text(L"Time Blocks", D2D1::RectF(bc.left + 18.0f, bc.top + 14.0f, bc.right - 18.0f, bc.top + 36.0f), fmt_h2_.Get(), kTextSecondary);

    if (tasks_.empty()) {
        draw_placeholder_message(
            D2D1::RectF(bc.left, bc.top + 38.0f, bc.right, bc.bottom - 6.0f),
            L"No scheduled blocks",
            L"Add a time block with an optional first step and target link.",
            L"New Block…", "sc_emp_b", [this]() { open_modal(ModalKind::NewBlock); });
    } else {
        float ty = bc.top + 46.0f;
        int row_idx = 0;
        const std::string today_bucket = SqliteStore::compute_day_bucket(now_epoch(), settings_.daily_reset_hour);
        for (const auto& t : tasks_) {
            const bool done_today = task_completed_for_day(t, today_bucket);
            D2D1_RECT_F r = D2D1::RectF(bc.left + 14.0f, ty, bc.right - 14.0f, ty + 50.0f);
            if (t.active) {
                draw_glass_well(r, true, kCornerRadius);
            } else if (row_idx % 2 == 1) {
                brush_->SetColor(kRowAltBg);
                dc_->FillRoundedRectangle(D2D1::RoundedRect(r, kCornerRadius, kCornerRadius), brush_.Get());
            } else {
                draw_glass_well(r, false, kCornerRadius);
            }
            draw_text(to_wide(t.start_time), D2D1::RectF(r.left + 14.0f, r.top + 6.0f, r.left + 64.0f, r.top + 26.0f), fmt_mono_.Get(), kTextSecondary);
            draw_text(to_wide(std::to_string(t.duration_minutes) + " min"), D2D1::RectF(r.left + 14.0f, r.top + 26.0f, r.left + 64.0f, r.bottom - 4.0f), fmt_small_.Get(), kTextMuted);
            draw_text(to_wide(t.title + (done_today ? " ✓" : "")), D2D1::RectF(r.left + 74.0f, r.top + 6.0f, r.right - 202.0f, r.top + 26.0f),
                      t.active ? fmt_body_bold_.Get() : fmt_body_.Get(), done_today ? kTextMuted : kTextPrimary);
            std::string sub_meta = std::string(bucket_label(t.bucket)) + "   " + strictness_label(t.strictness);
            if (task_is_repeating(t)) {
                sub_meta += "   " + repeat_mask_label(t.repeat_days_mask);
            }
            if (!t.allowed_apps.empty()) {
                const size_t n_wl = GuardEngine::parse_token_list(t.allowed_apps).size();
                if (n_wl > 0) {
                    sub_meta += "   " + std::to_string(n_wl) + (n_wl == 1 ? " allowed app" : " allowed apps");
                }
            }
            draw_text(to_wide(sub_meta),
                      D2D1::RectF(r.left + 74.0f, r.top + 26.0f, r.right - 202.0f, r.bottom - 4.0f), fmt_small_.Get(), kTextMuted);

            if (t.active && !done_today) {
                draw_pill(D2D1::RectF(r.right - 194.0f, r.top + 15.0f, r.right - 138.0f, r.bottom - 15.0f),
                          L"Active", rgba(84, 174, 255, 0.20f), kAccentCyan);
            } else {
                draw_button_dyn(D2D1::RectF(r.right - 194.0f, r.top + 10.0f, r.right - 138.0f, r.bottom - 10.0f), L"Start", "sb_go_" + t.id, 0, [this, tid = t.id, target = t.launch_target]() {
                    sched_.start_task(tid, false, now_epoch());
                    settings_.off_duty = false;
                    if (!target.empty()) PlatformWin::launch_target(target);
                    reload_cache();
                    switch_page(NavPage::Today);
                });
            }
            draw_button_dyn(D2D1::RectF(r.right - 132.0f, r.top + 10.0f, r.right - 84.0f, r.bottom - 10.0f), L"Edit", "sb_ed_" + t.id, 0, [this, copy = t]() {
                open_edit_task(copy);
            });
            draw_button_dyn(D2D1::RectF(r.right - 78.0f, r.top + 10.0f, r.right - 44.0f, r.bottom - 10.0f), L"♪", "sb_pl_" + t.id, 0, [this, p = t.pad]() { play_pad_preview(p); });
            draw_button_dyn(D2D1::RectF(r.right - 38.0f, r.top + 10.0f, r.right - 8.0f, r.bottom - 10.0f), L"×", "sb_dl_" + t.id, 6, [this, copy = t]() {
                undo_kind_ = UndoKind::Task;
                undo_task_ = copy;
                db_.delete_task(copy.id);
                reload_cache();
                show_toast(L"Block deleted", /*with_undo=*/true);
            });
            ty += 58.0f;
            ++row_idx;
        }
    }
    y = bc.bottom + kSectionSpacing;

    const float hab_h = habits_.empty() ? 156.0f : (54.0f + static_cast<float>(habits_.size()) * 58.0f);
    D2D1_RECT_F hc = D2D1::RectF(view.left, y, view.right, y + hab_h);
    draw_glass_card(hc);
    draw_text(L"Event-Anchored Habits", D2D1::RectF(hc.left + 18.0f, hc.top + 14.0f, hc.right - 18.0f, hc.top + 36.0f), fmt_h2_.Get(), kTextSecondary);

    if (habits_.empty()) {
        draw_placeholder_message(
            D2D1::RectF(hc.left, hc.top + 38.0f, hc.right, hc.bottom - 6.0f),
            L"No event-anchored habits",
            L"Trigger brief reminders on system unlock, idle return, or after a focus block.",
            L"New Habit…", "sc_emp_h", [this]() { open_modal(ModalKind::NewHabit); });
    } else {
        float hy = hc.top + 46.0f;
        int row_idx = 0;
        for (const auto& h : habits_) {
            D2D1_RECT_F r = D2D1::RectF(hc.left + 14.0f, hy, hc.right - 14.0f, hy + 50.0f);
            if (row_idx % 2 == 1) {
                brush_->SetColor(kRowAltBg);
                dc_->FillRoundedRectangle(D2D1::RoundedRect(r, kCornerRadius, kCornerRadius), brush_.Get());
            } else {
                draw_glass_well(r, false, kCornerRadius);
            }
            draw_text(to_wide(trigger_type_label(h.trigger_type)), D2D1::RectF(r.left + 14.0f, r.top, r.left + 114.0f, r.bottom), fmt_mono_.Get(), kAccentMint);
            if (h.tiny_action.empty()) {
                draw_text(to_wide(h.title), D2D1::RectF(r.left + 122.0f, r.top, r.right - 142.0f, r.bottom), fmt_body_.Get(), kTextPrimary);
            } else {
                draw_text(to_wide(h.title), D2D1::RectF(r.left + 122.0f, r.top + 6.0f, r.right - 142.0f, r.top + 26.0f), fmt_body_.Get(), kTextPrimary);
                draw_text(to_wide(h.tiny_action), D2D1::RectF(r.left + 122.0f, r.top + 26.0f, r.right - 142.0f, r.bottom - 4.0f), fmt_small_.Get(), kTextMuted);
            }

            draw_button_dyn(D2D1::RectF(r.right - 134.0f, r.top + 10.0f, r.right - 86.0f, r.bottom - 10.0f), L"Edit", "sh_ed_" + h.id, 0, [this, copy = h]() {
                open_edit_habit(copy);
            });
            draw_button_dyn(D2D1::RectF(r.right - 80.0f, r.top + 10.0f, r.right - 44.0f, r.bottom - 10.0f), L"♪", "sh_pl_" + h.id, 0, [this, p = h.pad]() { play_pad_preview(p); });
            draw_button_dyn(D2D1::RectF(r.right - 38.0f, r.top + 10.0f, r.right - 8.0f, r.bottom - 10.0f), L"×", "sh_dl_" + h.id, 6, [this, copy = h]() {
                undo_kind_ = UndoKind::Habit;
                undo_habit_ = copy;
                db_.delete_habit(copy.id);
                reload_cache();
                show_toast(L"Habit deleted", /*with_undo=*/true);
            });
            hy += 58.0f;
            ++row_idx;
        }
    }
    return hc.bottom + 8.0f;
}

float AppWindow::draw_page_shelves(D2D1_RECT_F view, float y) {
    draw_text(L"Personal Shelves", D2D1::RectF(view.left, y, view.right - 126.0f, y + 34.0f), fmt_h1_.Get(), kTextPrimary);
    draw_button(D2D1::RectF(view.right - 114.0f, y + 2.0f, view.right, y + 34.0f), L"Add Item…", "sh_new", 1, [this]() { open_modal(ModalKind::NewShelfItem); });
    y += 46.0f;

    const wchar_t* tabs[4] = {L"Pending", L"To-Watch", L"To-Play", L"Hobbies"};
    const char* tids[4] = {"sht_0", "sht_1", "sht_2", "sht_3"};
    const float tw = (view.right - view.left - 24.0f) / 4.0f;
    for (int i = 0; i < 4; ++i) {
        const float tx = view.left + i * (tw + 8.0f);
        draw_button(D2D1::RectF(tx, y, tx + tw, y + 32.0f), tabs[i], tids[i], shelf_tab_ == i ? 5 : 0, [this, i]() { shelf_tab_ = i; });
    }
    y += 46.0f;

    std::vector<ShelfItem> filtered;
    for (const auto& it : shelves_) if (static_cast<int>(it.kind) == shelf_tab_) filtered.push_back(it);

    if (filtered.empty()) {
        D2D1_RECT_F empty = D2D1::RectF(view.left, y, view.right, y + 148.0f);
        draw_glass_card(empty);
        draw_placeholder_message(
            empty,
            std::wstring(L"No items in ") + tabs[shelf_tab_],
            L"Save items here for free-time suggestions.",
            L"Add Item…", "sh_emp_add", [this]() { open_modal(ModalKind::NewShelfItem); });
        return empty.bottom + 8.0f;
    }

    for (const auto& it : filtered) {
        D2D1_RECT_F card = D2D1::RectF(view.left, y, view.right, y + 66.0f);
        draw_glass_card(card, 12.0f);
        const bool has_prog = (it.kind == ShelfKind::ToWatch || !it.progress_cursor.empty());
        const float right_reserve = has_prog ? 284.0f : 236.0f;
        const float content_r = card.right - right_reserve;
        if (!it.progress_cursor.empty()) {
            const float pw = std::clamp(static_cast<float>(it.progress_cursor.size()) * 7.2f + 18.0f, 48.0f, 92.0f);
            draw_text(to_wide(it.title), D2D1::RectF(card.left + 16.0f, card.top + 10.0f, content_r - pw - 10.0f, card.top + 34.0f), fmt_h2_.Get(), kTextPrimary);
            draw_pill(D2D1::RectF(content_r - pw - 4.0f, card.top + 12.0f, content_r - 4.0f, card.top + 32.0f),
                      to_wide(it.progress_cursor), rgba(84, 174, 255, 0.16f), kAccentCyan);
        } else {
            draw_text(to_wide(it.title), D2D1::RectF(card.left + 16.0f, card.top + 10.0f, content_r, card.top + 34.0f), fmt_h2_.Get(), kTextPrimary);
        }
        draw_text(to_wide(std::to_string(it.est_minutes) + " min"),
                  D2D1::RectF(card.left + 16.0f, card.top + 36.0f, card.left + 70.0f, card.bottom - 8.0f), fmt_mono_.Get(), kTextMuted);
        if (!it.tiny_action.empty()) {
            draw_text(to_wide(it.tiny_action),
                      D2D1::RectF(card.left + 74.0f, card.top + 36.0f, content_r, card.bottom - 8.0f), fmt_small_.Get(), kTextMuted);
        }

        float rx = card.right - 12.0f;
        draw_button_dyn(D2D1::RectF(rx - 30.0f, card.top + 18.0f, rx, card.bottom - 18.0f), L"×", "sd_" + it.id, 6, [this, copy = it]() {
            undo_kind_ = UndoKind::Shelf;
            undo_shelf_ = copy;
            db_.delete_shelf_item(copy.id);
            reload_cache();
            show_toast(L"Item removed from shelf", /*with_undo=*/true);
        }); rx -= 36.0f;
        draw_button_dyn(D2D1::RectF(rx - 48.0f, card.top + 18.0f, rx, card.bottom - 18.0f), L"Edit", "se_" + it.id, 0, [this, copy = it]() {
            open_edit_shelf(copy);
        }); rx -= 54.0f;
        draw_button_dyn(D2D1::RectF(rx - 64.0f, card.top + 18.0f, rx, card.bottom - 18.0f), L"Open", "sl_" + it.id, 0, [this, it]() {
            if (it.launch_target.empty()) show_toast(L"No link or file configured for this item.");
            else if (!PlatformWin::launch_target(it.launch_target)) show_toast(L"Could not open target. Check the path or address.");
        }); rx -= 70.0f;
        draw_button_dyn(D2D1::RectF(rx - 52.0f, card.top + 18.0f, rx, card.bottom - 18.0f), L"5 min", "s5_" + it.id, 0, [this, it]() {
            const LifeBucket bkt = (it.kind == ShelfKind::Pending) ? LifeBucket::Work
                : (it.kind == ShelfKind::Hobby ? LifeBucket::Hobby : LifeBucket::Fun);
            sched_.start_ad_hoc(it.title, it.tiny_action, it.launch_target, bkt,
                                Strictness::L1_Gentle, 5, settings_.default_pad, true, now_epoch(), "shelf");
            if (!it.launch_target.empty()) PlatformWin::launch_target(it.launch_target);
            refresh_sightline();
            switch_page(NavPage::Today);
        }); rx -= 58.0f;
        if (has_prog) {
            draw_button_dyn(D2D1::RectF(rx - 42.0f, card.top + 18.0f, rx, card.bottom - 18.0f), L"+1", "sp_" + it.id, 0, [this, sid = it.id, title = it.title]() {
                const std::string nxt = db_.advance_shelf_progress(sid);
                const int64_t now_s = now_epoch();
                db_.add_milestone_event(MilestoneEvent{
                    0, SqliteStore::compute_day_bucket(now_s, settings_.daily_reset_hour),
                    now_s, "shelf_progress", title, nxt
                });
                reload_cache();
                show_toast(L"Updated to " + to_wide(nxt));
            });
        }
        y += 76.0f;
    }
    return y;
}

float AppWindow::draw_page_stats(D2D1_RECT_F view, float y) {
    const float w = view.right - view.left;
    draw_text(L"Statistics", D2D1::RectF(view.left, y, view.left + 150.0f, y + 34.0f), fmt_h1_.Get(), kTextPrimary);

    if (stats_mode_ == 0) {
        draw_button(D2D1::RectF(view.right - 210.0f, y + 2.0f, view.right - 126.0f, y + 34.0f), L"Goals…", "st_gls", 0, [this]() {
            open_modal(ModalKind::ProgressGoals);
        });
        draw_button(D2D1::RectF(view.right - 118.0f, y + 2.0f, view.right, y + 34.0f), L"Copy Digest", "st_cpy", 1, [this]() {
            if (PlatformWin::copy_to_clipboard(hwnd_, build_real_coach_digest())) show_toast(L"Coach digest copied to clipboard");
        });
    } else if (stats_mode_ == 1) {
        float rx = view.right;
        draw_button(D2D1::RectF(rx - 118.0f, y + 2.0f, rx, y + 34.0f), L"Copy Digest", "st_cpy", 1, [this]() {
            if (PlatformWin::copy_to_clipboard(hwnd_, build_real_coach_digest())) show_toast(L"Coach digest copied to clipboard");
        }); rx -= 126.0f;
        draw_button(D2D1::RectF(rx - 108.0f, y + 2.0f, rx, y + 34.0f), L"Categories…", "st_cat", 0, [this]() {
            open_modal(ModalKind::CategoryRules);
        }); rx -= 116.0f;
        if (w >= 620.0f) {
            draw_button(D2D1::RectF(rx - 82.0f, y + 2.0f, rx, y + 34.0f), L"Export…", "st_exp", 0, [this]() {
                export_activity_file();
            }); rx -= 90.0f;
            draw_button(D2D1::RectF(rx - 82.0f, y + 2.0f, rx, y + 34.0f), L"Import…", "st_imp", 0, [this]() {
                import_activitywatch_file();
            });
        }
    } else {
        draw_button(D2D1::RectF(view.right - 224.0f, y + 2.0f, view.right - 126.0f, y + 34.0f), L"Calibrate…", "st_cal", 0, [this]() { open_modal(ModalKind::CalibrateMouse); });
        draw_button(D2D1::RectF(view.right - 118.0f, y + 2.0f, view.right, y + 34.0f), L"Copy Digest", "st_cpy", 1, [this]() {
            if (PlatformWin::copy_to_clipboard(hwnd_, build_real_coach_digest())) show_toast(L"Coach digest copied to clipboard");
        });
    }
    y += 46.0f;

    // Row 2: Segmented mode switcher (Progress | Activity | Input) on left; range selector on right
    draw_button(D2D1::RectF(view.left, y, view.left + 88.0f, y + 32.0f), L"Progress", "st_m0", stats_mode_ == 0 ? 5 : 0, [this]() {
        stats_mode_ = 0;
        refresh_progress_summary();
    });
    draw_button(D2D1::RectF(view.left + 94.0f, y, view.left + 178.0f, y + 32.0f), L"Activity", "st_m1", stats_mode_ == 1 ? 5 : 0, [this]() {
        stats_mode_ = 1;
        refresh_activity_summary();
    });
    draw_button(D2D1::RectF(view.left + 184.0f, y, view.left + 252.0f, y + 32.0f), L"Input", "st_m2", stats_mode_ == 2 ? 5 : 0, [this]() {
        stats_mode_ = 2;
    });

    if (stats_mode_ == 0 || stats_mode_ == 1) {
        const wchar_t* r_labels[4] = {L"Today", L"7 Days", L"30 Days", L"All"};
        const char* r_ids[4] = {"sr_0", "sr_1", "sr_2", "sr_3"};
        const float r_ws[4] = {64.0f, 68.0f, 74.0f, 48.0f};
        const bool wrap_ranges = (w < 544.0f);
        if (wrap_ranges) {
            y += 40.0f;
            float lx = view.left;
            for (int i = 0; i < 4; ++i) {
                draw_button(D2D1::RectF(lx, y, lx + r_ws[i], y + 32.0f), r_labels[i], r_ids[i], stats_range_ == i ? 5 : 0, [this, i]() {
                    stats_range_ = i;
                    refresh_progress_summary();
                    refresh_activity_summary();
                });
                lx += r_ws[i] + 6.0f;
            }
        } else {
            float rx = view.right;
            for (int i = 3; i >= 0; --i) {
                draw_button(D2D1::RectF(rx - r_ws[i], y, rx, y + 32.0f), r_labels[i], r_ids[i], stats_range_ == i ? 5 : 0, [this, i]() {
                    stats_range_ = i;
                    refresh_progress_summary();
                    refresh_activity_summary();
                });
                rx -= r_ws[i] + 6.0f;
            }
        }
    }
    y += 44.0f;

    // =========================================================================
    // MODE 0: PRODUCTIVITY & PROGRESS (Non-Punitive Consistency, Chosen Momentum, Highlights)
    // =========================================================================
    if (stats_mode_ == 0) {
        const auto& ps = progress_summary_;
        const bool grid2x2 = (w < 680.0f);

        const std::wstring cons_val = std::to_wstring(ps.qualified_days) + L" of " +
                                      std::to_wstring(ps.consistency_window_days) + L" days";
        std::wstring cons_sub;
        D2D1_COLOR_F cons_sub_col = kTextMuted;
        if (ps.consistency_target_pct > 0) {
            if (ps.goal_met) {
                cons_sub = L"Goal met";
                cons_sub_col = kAccentMint;
            } else {
                cons_sub = L"Target " + std::to_wstring(ps.consistency_target_pct) + L"%";
            }
        } else {
            cons_sub = std::to_wstring(ps.consistency_pct) + L"%";
        }

        const std::wstring intent_val = (ps.intentional_pct >= 0)
            ? (std::to_wstring(ps.intentional_pct) + L"%")
            : L"—";

        std::wstring sess_sub;
        D2D1_COLOR_F sess_sub_col = kTextMuted;
        if (ps.tiny_breakthroughs > 0) {
            sess_sub = std::to_wstring(ps.tiny_breakthroughs) + L" from 5 min";
            sess_sub_col = kAccentMint;
        } else if (ps.partial_sessions > 0) {
            sess_sub = L"+" + std::to_wstring(ps.partial_sessions) + L" partial";
        }

        struct ProgressKpi {
            std::wstring label;
            std::wstring value;
            std::wstring right_meta;
            D2D1_COLOR_F val_col;
            D2D1_COLOR_F meta_col;
            float bar_ratio;   // < 0 => no bar
            float target_tick; // > 0 => vertical goal marker on bar
            D2D1_COLOR_F bar_col;
        };
        const ProgressKpi kpis[4] = {
            {
                L"Consistency", cons_val, cons_sub,
                ps.goal_met ? kAccentMint : kTextPrimary, cons_sub_col,
                static_cast<float>(ps.consistency_pct) / 100.0f,
                (ps.consistency_target_pct > 0) ? (static_cast<float>(ps.consistency_target_pct) / 100.0f) : -1.0f,
                ps.goal_met ? kAccentMint : kAccentCyan
            },
            {
                L"Focus time", format_duration_hm(ps.focus_seconds),
                (ps.partial_sessions > 0 && ps.tiny_breakthroughs > 0)
                    ? (L"+" + std::to_wstring(ps.partial_sessions) + L" partial")
                    : L"",
                kAccentCyan, kTextMuted, -1.0f, -1.0f, kAccentCyan
            },
            {
                L"Sessions", std::to_wstring(ps.completed_blocks), sess_sub,
                kAccentMint, sess_sub_col, -1.0f, -1.0f, kAccentMint
            },
            {
                L"Intentional time", intent_val, L"",
                (ps.intentional_pct >= 80) ? kAccentMint : kTextPrimary, kTextMuted,
                (ps.intentional_pct >= 0) ? (static_cast<float>(ps.intentional_pct) / 100.0f) : -1.0f,
                -1.0f, kAccentMint
            }
        };

        auto draw_kpi_card = [&](D2D1_RECT_F c, const ProgressKpi& k) {
            draw_glass_card(c, 12.0f);
            const float meta_w = k.right_meta.empty() ? 0.0f : 84.0f;
            draw_text(k.label, D2D1::RectF(c.left + 14.0f, c.top + 10.0f, c.right - 14.0f - meta_w, c.top + 27.0f),
                      fmt_small_.Get(), kTextMuted);
            if (!k.right_meta.empty()) {
                draw_text(k.right_meta, D2D1::RectF(c.right - 14.0f - meta_w, c.top + 10.0f, c.right - 14.0f, c.top + 27.0f),
                          fmt_small_right_.Get(), k.meta_col);
            }
            const float val_top = (k.bar_ratio >= 0.0f) ? (c.top + 26.0f) : (c.top + 30.0f);
            draw_text(k.value, D2D1::RectF(c.left + 14.0f, val_top, c.right - 14.0f, val_top + 26.0f),
                      fmt_h1_.Get(), k.val_col);
            if (k.bar_ratio >= 0.0f) {
                D2D1_RECT_F tr = D2D1::RectF(c.left + 14.0f, c.bottom - 11.0f, c.right - 14.0f, c.bottom - 7.0f);
                brush_->SetColor(rgba(255, 255, 255, 0.08f));
                dc_->FillRoundedRectangle(D2D1::RoundedRect(tr, 2.0f, 2.0f), brush_.Get());
                const float tw = tr.right - tr.left;
                const float fw = tw * std::clamp(k.bar_ratio, 0.0f, 1.0f);
                if (fw > 1.0f) {
                    brush_->SetColor(k.bar_col);
                    dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(tr.left, tr.top, tr.left + std::max(4.0f, fw), tr.bottom), 2.0f, 2.0f), brush_.Get());
                }
                if (k.target_tick > 0.01f && k.target_tick < 0.99f) {
                    const float tx = std::floor(tr.left + tw * k.target_tick) + 0.5f;
                    brush_->SetColor(rgba(246, 251, 255, 0.68f));
                    dc_->DrawLine(D2D1::Point2F(tx, tr.top - 2.0f), D2D1::Point2F(tx, tr.bottom + 2.0f), brush_.Get(), 1.5f);
                }
            }
        };

        if (grid2x2) {
            const float cw = (w - 12.0f) * 0.5f;
            for (int i = 0; i < 4; ++i) {
                const float cx = view.left + (i % 2) * (cw + 12.0f);
                const float cy = y + (i / 2) * 78.0f;
                draw_kpi_card(D2D1::RectF(cx, cy, cx + cw, cy + 68.0f), kpis[i]);
            }
            y += 158.0f;
        } else {
            const float cw = (w - 36.0f) / 4.0f;
            for (int i = 0; i < 4; ++i) {
                const float cx = view.left + i * (cw + 12.0f);
                draw_kpi_card(D2D1::RectF(cx, y, cx + cw, y + 72.0f), kpis[i]);
            }
            y += 84.0f;
        }

        // Rolling Consistency Strip + 14-Day Chosen Life Momentum (Work + Hobby + Fun stacked bars)
        progress_bar_rects_.clear();
        consistency_tile_rects_.clear();
        D2D1_RECT_F mc = D2D1::RectF(view.left, y, view.right, y + 236.0f);
        draw_glass_card(mc);
        draw_text(L"Chosen Momentum", D2D1::RectF(mc.left + 16.0f, mc.top + 12.0f, mc.left + 210.0f, mc.top + 34.0f), fmt_h2_.Get(), kTextSecondary);

        // Header right-aligned dynamic readout (tile hover -> bar hover -> calm default summary)
        std::wstring m_right;
        bool m_right_hi = false;
        if (hovered_consistency_tile_ >= 0 && hovered_consistency_tile_ < static_cast<int>(ps.rolling_days.size())) {
            const auto& pt = ps.rolling_days[static_cast<size_t>(hovered_consistency_tile_)];
            const int64_t chosen_s = std::max(pt.focus_seconds, pt.work_seconds + pt.hobby_seconds + pt.fun_seconds);
            const std::wstring state_lbl = pt.qualified ? L"Active" : (pt.light_day ? L"Light day" : L"Rest day");
            m_right = to_wide(pt.short_label) + L"   " + state_lbl;
            if (chosen_s > 0) m_right += L"   " + format_duration_hm(chosen_s);
            if (pt.completed_blocks > 0) {
                m_right += L"   " + std::to_wstring(pt.completed_blocks) + (pt.completed_blocks == 1 ? L" block" : L" blocks");
            }
            m_right_hi = true;
        } else if (hovered_progress_bar_ >= 0 && hovered_progress_bar_ < static_cast<int>(ps.daily_14d.size())) {
            const auto& pt = ps.daily_14d[static_cast<size_t>(hovered_progress_bar_)];
            const int64_t total_s = std::max(pt.focus_seconds, pt.work_seconds + pt.hobby_seconds + pt.fun_seconds);
            m_right = to_wide(pt.short_label) + L"   " + format_duration_hm(total_s);
            if (pt.hobby_seconds >= 60) m_right += L"   Hobby " + format_duration_hm(pt.hobby_seconds);
            if (pt.fun_seconds >= 60) m_right += L"   Fun " + format_duration_hm(pt.fun_seconds);
            if (pt.completed_blocks > 0) {
                m_right += L"   " + std::to_wstring(pt.completed_blocks) + (pt.completed_blocks == 1 ? L" block" : L" blocks");
            }
            m_right_hi = true;
        } else {
            m_right = L"Last " + std::to_wstring(ps.consistency_window_days) + L" days: " +
                      std::to_wstring(ps.qualified_days) + L" active";
            if (ps.light_days > 0) m_right += L"   " + std::to_wstring(ps.light_days) + L" light";
        }
        draw_text(m_right, D2D1::RectF(mc.left + 214.0f, mc.top + 12.0f, mc.right - 16.0f, mc.top + 34.0f),
                  fmt_small_right_.Get(), m_right_hi ? kAccentCyan : kTextMuted);

        // Rolling consistency tile strip (non-punitive: rest days are calm neutral wells, never red)
        D2D1_RECT_F strip = D2D1::RectF(mc.left + 16.0f, mc.top + 42.0f, mc.right - 16.0f, mc.top + 70.0f);
        draw_glass_well(strip, false, 8.0f);
        const size_t n_roll = ps.rolling_days.size();
        if (n_roll > 0) {
            const float spad = 8.0f;
            const float sgap = (n_roll > 24) ? 3.0f : 4.0f;
            const float avail_sw = (strip.right - strip.left) - spad * 2.0f;
            const float tile_w = std::max(6.0f, (avail_sw - sgap * static_cast<float>(n_roll - 1)) / static_cast<float>(n_roll));
            consistency_tile_rects_.resize(n_roll);
            for (size_t i = 0; i < n_roll; ++i) {
                const auto& pt = ps.rolling_days[i];
                const float tx = strip.left + spad + static_cast<float>(i) * (tile_w + sgap);
                D2D1_RECT_F tr = D2D1::RectF(tx, strip.top + 7.0f, tx + tile_w, strip.bottom - 7.0f);
                consistency_tile_rects_[i] = clip_hit_rect(D2D1::RectF(tx - 1.0f, strip.top, tx + tile_w + 1.0f, strip.bottom));
                const bool is_today = (i + 1 == n_roll);
                const bool hov = (hovered_consistency_tile_ == static_cast<int>(i));

                if (pt.qualified) {
                    brush_->SetColor(is_today ? kAccentMint : rgba(92, 212, 255, 0.80f));
                } else if (pt.light_day) {
                    brush_->SetColor(rgba(84, 174, 255, 0.34f));
                } else {
                    brush_->SetColor(rgba(255, 255, 255, 0.07f));
                }
                dc_->FillRoundedRectangle(D2D1::RoundedRect(tr, 3.5f, 3.5f), brush_.Get());
                if (hov || is_today) {
                    brush_->SetColor(hov ? kTextPrimary : rgba(186, 232, 255, 0.45f));
                    dc_->DrawRoundedRectangle(inset_rrect(tr, 3.5f, 1.0f), brush_.Get(), 1.0f);
                }
            }
        }

        // 14-Day Chosen Life Stacked Bar Chart (Work + Hobby + Fun)
        D2D1_RECT_F chart = D2D1::RectF(mc.left + 16.0f, mc.top + 80.0f, mc.right - 16.0f, mc.bottom - 34.0f);
        draw_glass_well(chart, false, 10.0f);

        auto split_chosen_day = [](const DailyProgressPoint& pt, int64_t& w_s, int64_t& h_s, int64_t& f_s) {
            w_s = pt.work_seconds;
            h_s = pt.hobby_seconds;
            f_s = pt.fun_seconds;
            const int64_t act_sum = w_s + h_s + f_s;
            if (pt.focus_seconds > act_sum) {
                w_s += (pt.focus_seconds - act_sum);
            }
        };

        int64_t max_day_s = 1800; // 30m minimum visual scale so small wins look truthful & proportionate
        bool any_bar = false;
        for (const auto& pt : ps.daily_14d) {
            int64_t ws = 0, hs = 0, fs = 0;
            split_chosen_day(pt, ws, hs, fs);
            const int64_t v = ws + hs + fs;
            if (v > 0) any_bar = true;
            max_day_s = std::max(max_day_s, v);
        }

        const size_t n_days = ps.daily_14d.size();
        if (n_days > 0) {
            const float pad_x = 12.0f;
            const float gap_x = 8.0f;
            const float avail_w = (chart.right - chart.left) - pad_x * 2.0f;
            const float bar_w = std::max(8.0f, (avail_w - gap_x * static_cast<float>(n_days - 1)) / static_cast<float>(n_days));
            const float max_h = (chart.bottom - chart.top) - 20.0f;
            const float base_y = chart.bottom - 8.0f;

            progress_bar_rects_.resize(n_days);
            for (size_t i = 0; i < n_days; ++i) {
                const auto& pt = ps.daily_14d[i];
                const float bx = chart.left + pad_x + static_cast<float>(i) * (bar_w + gap_x);
                int64_t ws = 0, hs = 0, fs = 0;
                split_chosen_day(pt, ws, hs, fs);
                const int64_t val = ws + hs + fs;
                const float ratio = static_cast<float>(val) / static_cast<float>(max_day_s);
                const float total_bh = (val > 0) ? std::max(8.0f, max_h * std::clamp(ratio, 0.0f, 1.0f)) : 4.0f;
                const bool is_today = (i + 1 == n_days);
                const bool hov = (hovered_progress_bar_ == static_cast<int>(i));

                D2D1_RECT_F hit_col = D2D1::RectF(bx - 2.0f, chart.top, bx + bar_w + 2.0f, chart.bottom);
                progress_bar_rects_[i] = clip_hit_rect(hit_col);

                D2D1_RECT_F full_bar = D2D1::RectF(bx, base_y - total_bh, bx + bar_w, base_y);
                if (val > 0) {
                    const int64_t seg_v[3] = {ws, hs, fs};
                    const D2D1_COLOR_F seg_c[3] = {kAccentSapphire, kAccentCyan, kAccentMint};
                    int seg_cnt = 0;
                    for (int s = 0; s < 3; ++s) if (seg_v[s] > 0) ++seg_cnt;
                    const float seg_gap = (seg_cnt > 1) ? 2.0f : 0.0f;
                    const float usable_h = std::max(4.0f, total_bh - seg_gap * static_cast<float>(seg_cnt - 1));
                    float cur_bot = base_y;
                    int drawn = 0;
                    for (int s = 0; s < 3; ++s) {
                        if (seg_v[s] <= 0) continue;
                        const bool is_last = (drawn + 1 == seg_cnt);
                        const float sh = is_last
                            ? std::max(3.0f, cur_bot - full_bar.top)
                            : std::max(3.0f, usable_h * (static_cast<float>(seg_v[s]) / static_cast<float>(val)));
                        const float seg_top = std::max(full_bar.top, cur_bot - sh);
                        brush_->SetColor(seg_c[s]);
                        dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx, seg_top, bx + bar_w, cur_bot), 3.0f, 3.0f), brush_.Get());
                        cur_bot = seg_top - seg_gap;
                        ++drawn;
                    }
                    if (hov || is_today) {
                        brush_->SetColor(hov ? kTextPrimary : rgba(196, 234, 255, 0.45f));
                        dc_->DrawRoundedRectangle(inset_rrect(full_bar, 3.5f, 1.1f), brush_.Get(), 1.1f);
                    }
                } else {
                    brush_->SetColor(hov ? rgba(180, 214, 248, 0.28f) : rgba(255, 255, 255, 0.07f));
                    dc_->FillRoundedRectangle(D2D1::RoundedRect(full_bar, 2.0f, 2.0f), brush_.Get());
                }

                // Clean sparse x-axis labels (Day 1, Day 7, Today)
                if (i == 0 || i == 6 || is_today) {
                    draw_text(to_wide(pt.short_label),
                              D2D1::RectF(bx - 16.0f, mc.bottom - 28.0f, bx + bar_w + 16.0f, mc.bottom - 8.0f),
                              fmt_small_center_.Get(), is_today ? kAccentCyan : kTextMuted);
                }
            }
        }
        if (!any_bar) {
            draw_text(L"Start a focus block, hobby session, or activity to build momentum.",
                      chart, fmt_small_center_.Get(), kTextMuted);
        }
        y = mc.bottom + 14.0f;

        // Chosen Life Balance Card (Work · Hobby · Fun vs Mindless Drift + Drift Delta)
        D2D1_RECT_F bc = D2D1::RectF(view.left, y, view.right, y + 104.0f);
        draw_glass_card(bc);
        draw_text(L"Chosen Life Balance", D2D1::RectF(bc.left + 16.0f, bc.top + 12.0f, bc.left + 200.0f, bc.top + 34.0f), fmt_h2_.Get(), kTextSecondary);
        const int64_t bal_total = ps.work_seconds + ps.hobby_seconds + ps.fun_seconds + ps.drift_seconds;
        if (ps.prior_drift_seconds >= 0 && ps.drift_seconds + 60 <= ps.prior_drift_seconds) {
            const int64_t saved = ps.prior_drift_seconds - ps.drift_seconds;
            draw_text(L"Drift down " + format_duration_hm(saved),
                      D2D1::RectF(bc.right - 220.0f, bc.top + 12.0f, bc.right - 16.0f, bc.top + 34.0f),
                      fmt_mono_right_.Get(), kAccentMint);
        } else if (bal_total > 0) {
            draw_text(L"Intentional " + intent_val, D2D1::RectF(bc.right - 160.0f, bc.top + 12.0f, bc.right - 16.0f, bc.top + 34.0f),
                      fmt_mono_right_.Get(), kAccentMint);
        }

        D2D1_RECT_F bbar = D2D1::RectF(bc.left + 16.0f, bc.top + 44.0f, bc.right - 16.0f, bc.top + 62.0f);
        draw_glass_well(bbar, false, 6.0f);
        const int64_t bvals[4] = {ps.work_seconds, ps.hobby_seconds, ps.fun_seconds, ps.drift_seconds};
        const D2D1_COLOR_F bcols[4] = {kAccentSapphire, kAccentCyan, kAccentMint, kAccentPink};
        const wchar_t* blbls[4] = {L"Work", L"Hobby", L"Fun", L"Drift"};

        if (bal_total > 0) {
            float sx = bbar.left + 2.0f;
            const float bw_tot = (bbar.right - bbar.left) - 4.0f;
            for (int i = 0; i < 4; ++i) {
                if (bvals[i] <= 0) continue;
                const float sw = std::max(4.0f, bw_tot * static_cast<float>(bvals[i]) / static_cast<float>(bal_total));
                brush_->SetColor(bcols[i]);
                dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(sx, bbar.top + 2.0f, std::min(bbar.right - 2.0f, sx + sw), bbar.bottom - 2.0f), 4.0f, 4.0f), brush_.Get());
                sx += sw + 2.0f;
            }
        } else {
            draw_text(L"No categorized activity recorded in this range yet.", bbar, fmt_small_center_.Get(), kTextMuted);
        }

        const float leg_w = (bc.right - bc.left - 32.0f) / 4.0f;
        for (int i = 0; i < 4; ++i) {
            const float lx = bc.left + 16.0f + static_cast<float>(i) * leg_w;
            const float ly = bc.top + 72.0f;
            brush_->SetColor(bcols[i]);
            dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(lx, ly + 4.0f, lx + 10.0f, ly + 14.0f), 3.0f, 3.0f), brush_.Get());
            draw_text(std::wstring(blbls[i]) + L"  " + format_duration_hm(bvals[i]),
                      D2D1::RectF(lx + 15.0f, ly, lx + leg_w - 4.0f, ly + 18.0f), fmt_small_.Get(), kTextSecondary);
        }
        y = bc.bottom + 14.0f;

        // Conditional Rhythm & Highlights Card (shown only when real insights exist — zero clutter when empty)
        struct InsightItem {
            std::wstring label;
            std::wstring value;
            D2D1_COLOR_F col;
        };
        std::vector<InsightItem> insights;
        if (ps.tiny_breakthroughs > 0) {
            insights.push_back({
                L"5-minute breakthroughs",
                std::to_wstring(ps.tiny_breakthroughs) +
                    (ps.tiny_breakthroughs == 1 ? L" start" : L" starts") +
                    L" (" + format_duration_hm(ps.tiny_breakthrough_seconds) + L")",
                kAccentMint
            });
        }
        if (ps.quota_tracked_days > 0) {
            insights.push_back({
                L"Within service limits",
                std::to_wstring(ps.quota_within_days) + L" of " +
                    std::to_wstring(ps.quota_tracked_days) +
                    (ps.quota_tracked_days == 1 ? L" day" : L" days"),
                (ps.quota_within_days == ps.quota_tracked_days) ? kAccentMint : kAccentCyan
            });
        }
        if (!ps.best_focus_window.empty()) {
            insights.push_back({
                L"Peak focus window",
                to_wide(ps.best_focus_window) + L"  " + std::to_wstring(ps.best_focus_window_pct) + L"%",
                kAccentCyan
            });
        }
        if (ps.habits_done > 0 || ps.shelf_advances > 0 || ps.off_duty_evenings > 0) {
            std::wstring lbl = L"Habits & guilt-free rest";
            if (!ps.top_habit_anchor.empty()) {
                lbl = L"Habits & rest (" + to_wide(ps.top_habit_anchor) + L")";
            }
            std::wstring mtxt;
            if (ps.habits_done > 0) {
                mtxt = std::to_wstring(ps.habits_done) + (ps.habits_done == 1 ? L" habit" : L" habits");
            }
            if (ps.shelf_advances > 0) {
                if (!mtxt.empty()) mtxt += L"   ";
                mtxt += std::to_wstring(ps.shelf_advances) + (ps.shelf_advances == 1 ? L" shelf step" : L" shelf steps");
            }
            if (ps.off_duty_evenings > 0) {
                if (!mtxt.empty()) mtxt += L"   ";
                mtxt += std::to_wstring(ps.off_duty_evenings) + L" Off-Duty";
            }
            insights.push_back({lbl, mtxt, kTextPrimary});
        }

        if (!insights.empty()) {
            const bool two_col_ins = (w >= 580.0f && insights.size() > 1);
            const size_t rows = two_col_ins ? ((insights.size() + 1) / 2) : insights.size();
            const float ih = 46.0f + static_cast<float>(rows) * 46.0f;
            D2D1_RECT_F ic = D2D1::RectF(view.left, y, view.right, y + ih);
            draw_glass_card(ic);
            draw_text(L"Rhythm & Highlights", D2D1::RectF(ic.left + 16.0f, ic.top + 12.0f, ic.right - 16.0f, ic.top + 34.0f), fmt_h2_.Get(), kTextSecondary);

            const float cell_w = two_col_ins ? ((ic.right - ic.left - 40.0f) * 0.5f) : (ic.right - ic.left - 28.0f);
            for (size_t i = 0; i < insights.size(); ++i) {
                const size_t r = two_col_ins ? (i / 2) : i;
                const size_t c = two_col_ins ? (i % 2) : 0;
                const float ix = ic.left + 14.0f + static_cast<float>(c) * (cell_w + 12.0f);
                const float iy = ic.top + 42.0f + static_cast<float>(r) * 46.0f;
                D2D1_RECT_F cell = D2D1::RectF(ix, iy, ix + cell_w, iy + 38.0f);
                draw_glass_well(cell, false, kCornerRadius);
                draw_text(insights[i].label, D2D1::RectF(cell.left + 12.0f, cell.top + 3.0f, cell.right - 12.0f, cell.top + 18.0f),
                          fmt_small_.Get(), kTextMuted);
                draw_text(insights[i].value, D2D1::RectF(cell.left + 12.0f, cell.top + 18.0f, cell.right - 12.0f, cell.bottom - 2.0f),
                          fmt_body_.Get(), insights[i].col);
            }
            y = ic.bottom + 14.0f;
        }

        // Recent Sessions Card (Completed + Partial focus credit)
        const size_t win_n = std::min<size_t>(6, ps.recent_wins.size());
        const float wh = (win_n == 0) ? 154.0f : (52.0f + static_cast<float>(win_n) * 46.0f);
        D2D1_RECT_F wc = D2D1::RectF(view.left, y, view.right, y + wh);
        draw_glass_card(wc);
        draw_text(L"Recent Sessions", D2D1::RectF(wc.left + 16.0f, wc.top + 12.0f, wc.right - 16.0f, wc.top + 34.0f), fmt_h2_.Get(), kTextSecondary);

        if (win_n == 0) {
            draw_placeholder_message(
                D2D1::RectF(wc.left, wc.top + 38.0f, wc.right, wc.bottom - 6.0f),
                L"No focus sessions yet",
                L"Start a 5-minute or 25-minute block to build steady consistency.",
                L"Go to Today", "pr_go_td", [this]() { switch_page(NavPage::Today); });
        } else {
            float wy = wc.top + 44.0f;
            for (size_t i = 0; i < win_n; ++i) {
                const auto& win = ps.recent_wins[i];
                D2D1_RECT_F row = D2D1::RectF(wc.left + 14.0f, wy, wc.right - 14.0f, wy + 38.0f);
                if (i % 2 == 1) {
                    brush_->SetColor(kRowAltBg);
                    dc_->FillRoundedRectangle(D2D1::RoundedRect(row, kCornerRadius, kCornerRadius), brush_.Get());
                } else {
                    draw_glass_well(row, false, kCornerRadius);
                }
                const D2D1_COLOR_F bcol = (win.bucket == LifeBucket::Hobby) ? kAccentCyan
                    : (win.bucket == LifeBucket::Fun ? kAccentMint : kAccentSapphire);
                draw_pill(D2D1::RectF(row.left + 10.0f, row.top + 9.0f, row.left + 68.0f, row.bottom - 9.0f),
                          to_wide(bucket_label(win.bucket)), D2D1_COLOR_F{bcol.r, bcol.g, bcol.b, 0.16f}, bcol);
                draw_text(to_wide(win.title), D2D1::RectF(row.left + 76.0f, row.top, row.right - 134.0f, row.bottom), fmt_body_.Get(), kTextPrimary);
                if (win.extended_from_tiny) {
                    draw_pill(D2D1::RectF(row.right - 128.0f, row.top + 9.0f, row.right - 74.0f, row.bottom - 9.0f),
                              L"5 min+", rgba(110, 240, 207, 0.18f), kAccentMint);
                } else if (win.tiny_mode) {
                    draw_pill(D2D1::RectF(row.right - 124.0f, row.top + 9.0f, row.right - 74.0f, row.bottom - 9.0f),
                              L"5 min", rgba(110, 240, 207, 0.15f), kAccentMint);
                } else if (!win.completed) {
                    draw_pill(D2D1::RectF(row.right - 128.0f, row.top + 9.0f, row.right - 74.0f, row.bottom - 9.0f),
                              L"Partial", rgba(154, 184, 218, 0.14f), kTextSecondary);
                }
                draw_text(format_duration_hm(win.duration_sec), D2D1::RectF(row.right - 70.0f, row.top, row.right - 12.0f, row.bottom),
                          fmt_mono_right_.Get(), kTextSecondary);
                wy += 46.0f;
            }
        }
        return wc.bottom + 8.0f;
    }

    // =========================================================================
    // MODE 1: ACTIVITY (ActivityWatch Replacement + Manual Category Rules)
    // =========================================================================
    if (stats_mode_ == 1) {
        const bool has_filter = !in_activity_filter_.empty();
        draw_text_input(D2D1::RectF(view.left, y, has_filter ? (view.right - 38.0f) : view.right, y + 34.0f),
                        TextFieldId::ActivityFilter, in_activity_filter_, L"Filter apps, websites, or categories");
        if (has_filter) {
            draw_button(D2D1::RectF(view.right - 32.0f, y + 2.0f, view.right, y + 32.0f), L"×", "af_clr", 0, [this]() {
                in_activity_filter_.clear();
                refresh_activity_summary();
            });
        }
        y += 46.0f;

        // 4 Activity KPI cards
        const bool grid2x2 = (w < 560.0f);
        const std::pair<std::wstring, std::wstring> kpis[4] = {
            {L"Active time",    format_duration_hm(activity_summary_.active_seconds)},
            {L"Work & focus",   format_duration_hm(activity_summary_.work_seconds)},
            {L"Mindless drift", format_duration_hm(activity_summary_.drift_seconds)},
            {L"Away",           format_duration_hm(activity_summary_.afk_seconds)}
        };
        const D2D1_COLOR_F kpi_cols[4] = {kTextPrimary, kAccentCyan, kAccentPink, kTextSecondary};
        if (grid2x2) {
            const float cw = (w - 12.0f) * 0.5f;
            for (int i = 0; i < 4; ++i) {
                const float cx = view.left + (i % 2) * (cw + 12.0f);
                const float cy = y + (i / 2) * 84.0f;
                D2D1_RECT_F c = D2D1::RectF(cx, cy, cx + cw, cy + 72.0f);
                draw_glass_card(c, 12.0f);
                draw_text(kpis[i].first, D2D1::RectF(c.left + 14.0f, c.top + 11.0f, c.right - 12.0f, c.top + 29.0f), fmt_small_.Get(), kTextMuted);
                draw_text(kpis[i].second, D2D1::RectF(c.left + 14.0f, c.top + 33.0f, c.right - 12.0f, c.top + 61.0f), fmt_h1_.Get(), kpi_cols[i]);
            }
            y += 176.0f;
        } else {
            const float cw = (w - 36.0f) / 4.0f;
            for (int i = 0; i < 4; ++i) {
                const float cx = view.left + i * (cw + 12.0f);
                D2D1_RECT_F c = D2D1::RectF(cx, y, cx + cw, y + 74.0f);
                draw_glass_card(c, 12.0f);
                draw_text(kpis[i].first, D2D1::RectF(c.left + 14.0f, c.top + 11.0f, c.right - 12.0f, c.top + 29.0f), fmt_small_.Get(), kTextMuted);
                draw_text(kpis[i].second, D2D1::RectF(c.left + 14.0f, c.top + 33.0f, c.right - 12.0f, c.top + 62.0f), fmt_h1_.Get(), kpi_cols[i]);
            }
            y += 88.0f;
        }

        auto cat_color = [](const std::string& cat, LifeBucket b, bool afk) -> D2D1_COLOR_F {
            if (afk) return rgba(120, 144, 174, 0.35f);
            if (cat == "Mindless Drift") return kAccentPink;
            if (cat == "Work") return kAccentSapphire;
            if (cat == "Hobby") return kAccentCyan;
            if (cat == "Fun") return kAccentMint;
            if (cat == "Communication") return kAccentAmber;
            if (b == LifeBucket::Hobby) return kAccentCyan;
            if (b == LifeBucket::Fun) return kAccentMint;
            return rgba(154, 186, 224, 0.72f);
        };

        // Timeline Card
        timeline_hits_.clear();
        D2D1_RECT_F tlc = D2D1::RectF(view.left, y, view.right, y + 114.0f);
        draw_glass_card(tlc);
        draw_text(L"Activity Timeline", D2D1::RectF(tlc.left + 16.0f, tlc.top + 12.0f, tlc.left + 180.0f, tlc.top + 34.0f), fmt_h2_.Get(), kTextSecondary);

        std::wstring tl_info;
        if (hovered_timeline_idx_ >= 0 && hovered_timeline_idx_ < static_cast<int>(activity_summary_.timeline.size())) {
            const auto& ev = activity_summary_.timeline[static_cast<size_t>(hovered_timeline_idx_)];
            const std::string name = !ev.domain.empty() ? ev.domain : ev.app_exe;
            tl_info = to_wide(name + "  " + ev.category + "  ") + format_duration_hm(ev.end_epoch_s - ev.start_epoch_s);
        } else {
            const bool ext_ok = activity_watcher_.browser_extension_seen_recently(now_epoch());
            tl_info = ext_ok ? L"Browser extension active" : L"Window and title tracking";
        }
        draw_text(tl_info, D2D1::RectF(tlc.left + 184.0f, tlc.top + 12.0f, tlc.right - 16.0f, tlc.top + 34.0f),
                  fmt_small_right_.Get(), hovered_timeline_idx_ >= 0 ? kAccentCyan : kTextMuted);

        D2D1_RECT_F bar_well = D2D1::RectF(tlc.left + 16.0f, tlc.top + 44.0f, tlc.right - 16.0f, tlc.top + 74.0f);
        draw_glass_well(bar_well, false, 8.0f);

        if (activity_summary_.timeline.empty()) {
            draw_text(L"Activity segments appear automatically when switching windows.",
                      bar_well, fmt_small_center_.Get(), kTextMuted);
        } else {
            int64_t min_t = activity_summary_.timeline.front().start_epoch_s;
            int64_t max_t = activity_summary_.timeline.back().end_epoch_s;
            for (const auto& ev : activity_summary_.timeline) {
                min_t = std::min(min_t, ev.start_epoch_s);
                max_t = std::max(max_t, ev.end_epoch_s);
            }
            const double span_s = std::max<double>(60.0, static_cast<double>(max_t - min_t));
            const float bw = (bar_well.right - bar_well.left) - 6.0f;
            const float bx0 = bar_well.left + 3.0f;
            for (size_t i = 0; i < activity_summary_.timeline.size(); ++i) {
                const auto& ev = activity_summary_.timeline[i];
                const float x0 = bx0 + static_cast<float>((static_cast<double>(ev.start_epoch_s - min_t) / span_s) * bw);
                const float x1 = std::max(x0 + 2.0f, bx0 + static_cast<float>((static_cast<double>(ev.end_epoch_s - min_t) / span_s) * bw));
                D2D1_RECT_F seg = D2D1::RectF(x0, bar_well.top + 3.0f, std::min(bar_well.right - 3.0f, x1), bar_well.bottom - 3.0f);
                brush_->SetColor(cat_color(ev.category, ev.bucket, ev.is_afk));
                dc_->FillRoundedRectangle(D2D1::RoundedRect(seg, 3.0f, 3.0f), brush_.Get());
                timeline_hits_.push_back(TimelineHit{clip_hit_rect(seg), {}});
            }
        }

        // Compact legend under timeline
        const std::pair<const wchar_t*, D2D1_COLOR_F> legend[5] = {
            {L"Work", kAccentSapphire}, {L"Hobby", kAccentCyan}, {L"Fun", kAccentMint},
            {L"Drift", kAccentPink}, {L"Away", rgba(120, 144, 174, 0.55f)}
        };
        float lx = tlc.left + 16.0f;
        const float ly = tlc.top + 84.0f;
        for (const auto& [lbl, col] : legend) {
            brush_->SetColor(col);
            dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(lx, ly + 4.0f, lx + 10.0f, ly + 14.0f), 3.0f, 3.0f), brush_.Get());
            draw_text(lbl, D2D1::RectF(lx + 15.0f, ly, lx + 68.0f, ly + 18.0f), fmt_small_.Get(), kTextMuted);
            lx += 66.0f;
        }
        y = tlc.bottom + 14.0f;

        // Category Breakdown Card
        if (!activity_summary_.categories.empty()) {
            const size_t cat_n = std::min<size_t>(6, activity_summary_.categories.size());
            D2D1_RECT_F cc = D2D1::RectF(view.left, y, view.right, y + 48.0f + static_cast<float>(cat_n) * 28.0f);
            draw_glass_card(cc);
            draw_text(L"Categories", D2D1::RectF(cc.left + 16.0f, cc.top + 12.0f, cc.right - 16.0f, cc.top + 34.0f), fmt_h2_.Get(), kTextSecondary);
            const double total_act = std::max<double>(1.0, static_cast<double>(activity_summary_.active_seconds));
            float cy = cc.top + 40.0f;
            for (size_t i = 0; i < cat_n; ++i) {
                const auto& c = activity_summary_.categories[i];
                const float pct = static_cast<float>(static_cast<double>(c.seconds) / total_act);
                draw_text(to_wide(c.category), D2D1::RectF(cc.left + 16.0f, cy, cc.left + 146.0f, cy + 22.0f), fmt_small_.Get(), kTextPrimary);
                D2D1_RECT_F track = D2D1::RectF(cc.left + 152.0f, cy + 6.0f, cc.right - 118.0f, cy + 16.0f);
                brush_->SetColor(rgba(255, 255, 255, 0.06f));
                dc_->FillRoundedRectangle(D2D1::RoundedRect(track, 5.0f, 5.0f), brush_.Get());
                const float fw = std::max(4.0f, (track.right - track.left) * std::clamp(pct, 0.0f, 1.0f));
                brush_->SetColor(cat_color(c.category, c.bucket, false));
                dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(track.left, track.top, track.left + fw, track.bottom), 5.0f, 5.0f), brush_.Get());
                wchar_t pb[40]{};
                std::swprintf(pb, 40, L"%s (%d%%)", format_duration_hm(c.seconds).c_str(), static_cast<int>(std::round(pct * 100.0f)));
                draw_text(pb, D2D1::RectF(cc.right - 112.0f, cy, cc.right - 16.0f, cy + 22.0f), fmt_mono_right_.Get(), kTextSecondary);
                cy += 28.0f;
            }
            y = cc.bottom + 14.0f;
        }

        // Top Apps & Top Websites with 1-click clickable Category Pills!
        auto draw_ranked_card = [&](D2D1_RECT_F card, const wchar_t* title, const std::vector<ActivityItemTotal>& items,
                                    const char* match_field, const char* id_prefix,
                                    const wchar_t* empty_title, const wchar_t* empty_desc) {
            draw_glass_card(card);
            draw_text(title, D2D1::RectF(card.left + 16.0f, card.top + 12.0f, card.left + 144.0f, card.top + 34.0f), fmt_h2_.Get(), kTextSecondary);
            if (!items.empty()) {
                draw_text(L"Click category to edit", D2D1::RectF(card.left + 148.0f, card.top + 12.0f, card.right - 16.0f, card.top + 34.0f), fmt_small_right_.Get(), kTextMuted);
            }
            if (items.empty()) {
                draw_placeholder_message(D2D1::RectF(card.left, card.top + 36.0f, card.right, card.bottom - 6.0f),
                                         empty_title, empty_desc, L"", nullptr, nullptr);
                return;
            }
            const int64_t max_s = std::max<int64_t>(1, items.front().seconds);
            float ry = card.top + 42.0f;
            const size_t n = std::min<size_t>(8, items.size());
            for (size_t i = 0; i < n; ++i) {
                const auto& it = items[i];
                const float cat_w = std::clamp(static_cast<float>(it.category.size()) * 6.5f + 16.0f, 56.0f, 106.0f);
                const float dur_w = 56.0f;
                const float cat_r = card.right - 16.0f - dur_w - 6.0f;
                const float cat_l = cat_r - cat_w;

                draw_text(to_wide(it.label), D2D1::RectF(card.left + 16.0f, ry, cat_l - 8.0f, ry + 20.0f), fmt_small_.Get(), kTextPrimary);

                // Clickable 1-click category pill button!
                D2D1_RECT_F cbtn = D2D1::RectF(cat_l, ry, cat_r, ry + 20.0f);
                const D2D1_COLOR_F cc = cat_color(it.category, it.bucket, false);
                const std::string bid = std::string(id_prefix) + std::to_string(i);
                const uint64_t bh = hash_id(bid.c_str(), bid.size());
                const bool hov = pt_in_rect(mouse_x_, mouse_y_, clip_hit_rect(cbtn));
                brush_->SetColor(D2D1_COLOR_F{cc.r, cc.g, cc.b, hov ? 0.28f : 0.14f});
                dc_->FillRoundedRectangle(D2D1::RoundedRect(cbtn, 10.0f, 10.0f), brush_.Get());
                brush_->SetColor(D2D1_COLOR_F{cc.r, cc.g, cc.b, hov ? 0.65f : 0.30f});
                dc_->DrawRoundedRectangle(inset_rrect(cbtn, 10.0f, 1.0f), brush_.Get(), 1.0f);
                draw_text(to_wide(it.category), cbtn, fmt_small_center_.Get(), cc);
                buttons_.push_back(HitButton{clip_hit_rect(cbtn), bh, [this, lbl = it.label, mf = std::string(match_field), cat = it.category, b = it.bucket]() {
                    open_quick_categorize(lbl, mf, cat, b);
                }, true});

                draw_text(format_duration_hm(it.seconds), D2D1::RectF(card.right - 16.0f - dur_w, ry, card.right - 16.0f, ry + 20.0f), fmt_mono_right_.Get(), kTextSecondary);
                D2D1_RECT_F tr = D2D1::RectF(card.left + 16.0f, ry + 24.0f, card.right - 16.0f, ry + 30.0f);
                brush_->SetColor(rgba(255, 255, 255, 0.06f));
                dc_->FillRoundedRectangle(D2D1::RoundedRect(tr, 3.0f, 3.0f), brush_.Get());
                const float ratio = static_cast<float>(it.seconds) / static_cast<float>(max_s);
                brush_->SetColor(cc);
                dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(tr.left, tr.top, tr.left + std::max(4.0f, (tr.right - tr.left) * ratio), tr.bottom), 3.0f, 3.0f), brush_.Get());
                ry += 36.0f;
            }
        };

        const size_t max_rows = std::max<size_t>(std::min<size_t>(8, activity_summary_.top_apps.size()),
                                                 std::min<size_t>(8, activity_summary_.top_domains.size()));
        const float rank_h = max_rows == 0 ? 156.0f : (52.0f + static_cast<float>(max_rows) * 36.0f);
        if (w >= 620.0f) {
            const float cw = (w - 14.0f) * 0.5f;
            draw_ranked_card(D2D1::RectF(view.left, y, view.left + cw, y + rank_h),
                             L"Top Apps", activity_summary_.top_apps, "exe", "cat_a_",
                             L"No app activity yet", L"Switch between windows to record active time.");
            draw_ranked_card(D2D1::RectF(view.left + cw + 14.0f, y, view.right, y + rank_h),
                             L"Top Websites", activity_summary_.top_domains, "domain", "cat_d_",
                             L"No website activity yet", L"Browser sites appear here automatically.");
            return y + rank_h + 8.0f;
        } else {
            const float ah = activity_summary_.top_apps.empty() ? 148.0f : (52.0f + static_cast<float>(std::min<size_t>(8, activity_summary_.top_apps.size())) * 36.0f);
            draw_ranked_card(D2D1::RectF(view.left, y, view.right, y + ah),
                             L"Top Apps", activity_summary_.top_apps, "exe", "cat_a_",
                             L"No app activity yet", L"Switch between windows to record active time.");
            y += ah + 14.0f;
            const float dh = activity_summary_.top_domains.empty() ? 148.0f : (52.0f + static_cast<float>(std::min<size_t>(8, activity_summary_.top_domains.size())) * 36.0f);
            draw_ranked_card(D2D1::RectF(view.left, y, view.right, y + dh),
                             L"Top Websites", activity_summary_.top_domains, "domain", "cat_d_",
                             L"No website activity yet", L"Browser sites appear here automatically.");
            return y + dh + 8.0f;
        }
    }

    // =========================================================================
    // MODE 2: INPUT (Keyboard & Mouse Thermal Heatmaps)
    // =========================================================================
    const bool grid2x2 = (w < 560.0f);
    const std::pair<std::wstring, std::wstring> cards[4] = {
        {L"Mouse travel today", format_meters(telemetry_.mouse_meters_today)},
        {L"Keystrokes today",   format_count(telemetry_.keystrokes_today)},
        {L"Clicks today",       format_count(telemetry_.clicks_today)},
        {L"Completed blocks",   std::to_wstring(telemetry_.shipped_blocks_total)}
    };

    if (grid2x2) {
        const float cw = (w - 12.0f) * 0.5f;
        for (int i = 0; i < 4; ++i) {
            const float cx = view.left + (i % 2) * (cw + 12.0f);
            const float cy = y + (i / 2) * 86.0f;
            D2D1_RECT_F c = D2D1::RectF(cx, cy, cx + cw, cy + 74.0f);
            draw_glass_card(c, 12.0f);
            draw_text(cards[i].first, D2D1::RectF(c.left + 14.0f, c.top + 12.0f, c.right - 12.0f, c.top + 30.0f), fmt_small_.Get(), kTextMuted);
            draw_text(cards[i].second, D2D1::RectF(c.left + 14.0f, c.top + 34.0f, c.right - 12.0f, c.top + 62.0f), fmt_h1_.Get(), i == 3 ? kAccentMint : kTextPrimary);
        }
        y += 180.0f;
    } else {
        const float cw = (w - 36.0f) / 4.0f;
        for (int i = 0; i < 4; ++i) {
            const float cx = view.left + i * (cw + 12.0f);
            D2D1_RECT_F c = D2D1::RectF(cx, y, cx + cw, y + 76.0f);
            draw_glass_card(c, 12.0f);
            draw_text(cards[i].first, D2D1::RectF(c.left + 14.0f, c.top + 12.0f, c.right - 12.0f, c.top + 30.0f), fmt_small_.Get(), kTextMuted);
            draw_text(cards[i].second, D2D1::RectF(c.left + 14.0f, c.top + 34.0f, c.right - 12.0f, c.top + 64.0f), fmt_h1_.Get(), i == 3 ? kAccentMint : kTextPrimary);
        }
        y += 92.0f;
    }

    D2D1_RECT_F hm = D2D1::RectF(view.left, y, view.right, y + 324.0f);
    draw_glass_card(hm);
    draw_button(D2D1::RectF(hm.left + 16.0f, hm.top + 14.0f, hm.left + 104.0f, hm.top + 42.0f), L"Keyboard", "s_kb", stats_tab_ == 0 ? 5 : 0, [this]() { stats_tab_ = 0; });
    draw_button(D2D1::RectF(hm.left + 112.0f, hm.top + 14.0f, hm.left + 214.0f, hm.top + 42.0f), L"Mouse Move", "s_mm", stats_tab_ == 1 ? 5 : 0, [this]() { stats_tab_ = 1; });
    draw_button(D2D1::RectF(hm.left + 222.0f, hm.top + 14.0f, hm.left + 326.0f, hm.top + 42.0f), L"Mouse Clicks", "s_mc", stats_tab_ == 2 ? 5 : 0, [this]() { stats_tab_ = 2; });

    if (w >= 560.0f) {
        std::wstring right_lbl;
        if (stats_tab_ == 0 && hovered_key_idx_ >= 0 && hovered_key_idx_ < 30) {
            const uint32_t cnt = telemetry_.key_heat[static_cast<size_t>(hovered_key_idx_)];
            right_lbl = std::wstring(L"Key ") + kKeyLabels[hovered_key_idx_] + L": " +
                        std::to_wstring(cnt) + (cnt == 1 ? L" press" : L" presses");
        } else {
            right_lbl = L"All-time   " + format_meters(telemetry_.mouse_meters_total) + L"   " + format_count(telemetry_.keystrokes_total) + L" keys";
        }
        draw_text(right_lbl, D2D1::RectF(hm.left + 334.0f, hm.top + 14.0f, hm.right - 16.0f, hm.top + 42.0f),
                  fmt_mono_right_.Get(), (stats_tab_ == 0 && hovered_key_idx_ >= 0) ? kAccentCyan : kTextMuted);
    }

    D2D1_RECT_F well = D2D1::RectF(hm.left + 16.0f, hm.top + 54.0f, hm.right - 16.0f, hm.bottom - 16.0f);
    draw_glass_well(well, false, 10.0f);

    if (stats_tab_ == 0) {
        uint32_t max_k = 1;
        for (uint32_t v : telemetry_.key_heat) max_k = std::max(max_k, v);

        const int row_starts[3] = {0, 11, 21}, row_counts[3] = {11, 10, 9};
        const float pad = 12.0f, rh = std::min(56.0f, (well.bottom - well.top - pad * 2.0f - 16.0f) / 3.0f);
        const float kb_total_h = rh * 3.0f + 16.0f;
        const float kb_top = well.top + ((well.bottom - well.top) - kb_total_h) * 0.5f;
        key_rects_.resize(30);
        for (int row = 0; row < 3; ++row) {
            float total_u = 0.0f;
            for (int c = 0; c < row_counts[row]; ++c) {
                const int k = row_starts[row] + c;
                total_u += (k == 29) ? 3.0f : (k == 10 || k == 20 || k == 21) ? 1.5f : 1.0f;
            }
            const float avail_w = (well.right - well.left) - pad * 2.0f - (row_counts[row] - 1) * 6.0f;
            float kx = well.left + pad, ky = kb_top + row * (rh + 8.0f);
            for (int c = 0; c < row_counts[row]; ++c) {
                const int k = row_starts[row] + c;
                const float units = (k == 29) ? 3.0f : (k == 10 || k == 20 || k == 21) ? 1.5f : 1.0f;
                const float kw = avail_w * (units / total_u);
                D2D1_RECT_F kr = D2D1::RectF(kx, ky, kx + kw, ky + rh);
                key_rects_[static_cast<size_t>(k)] = clip_hit_rect(kr);
                const uint32_t cnt = telemetry_.key_heat[static_cast<size_t>(k)];
                const float ratio = static_cast<float>(cnt) / static_cast<float>(max_k);
                const float alpha = (cnt == 0) ? 0.06f : (0.14f + 0.68f * std::pow(ratio, 0.6f));
                brush_->SetColor(D2D1_COLOR_F{68.0f / 255.0f, 174.0f / 255.0f, 1.0f, alpha});
                dc_->FillRoundedRectangle(D2D1::RoundedRect(kr, 6.0f, 6.0f), brush_.Get());
                brush_->SetColor(rgba(196, 234, 255, (hovered_key_idx_ == k) ? 0.72f : (0.14f + alpha * 0.35f)));
                dc_->DrawRoundedRectangle(inset_rrect(kr, 6.0f, 1.0f), brush_.Get(), 1.0f);
                draw_text(kKeyLabels[k], kr, fmt_small_center_.Get(), cnt == 0 ? kTextMuted : kTextPrimary);
                kx += kw + 6.0f;
            }
        }
    } else {
        const bool is_clicks = (stats_tab_ == 2);
        const auto& grid = is_clicks ? telemetry_.click_grid : telemetry_.move_grid;
        bool has_samples = false;
        for (float v : grid) { if (v > 0.0001f) { has_samples = true; break; } }

        if (!has_samples) {
            draw_placeholder_message(
                well,
                is_clicks ? L"No mouse clicks recorded yet" : L"No mouse movement recorded yet",
                is_clicks ? L"Click activity across the screen appears here automatically."
                          : L"Pointer movement across the screen builds a live heatmap here.",
                L"", nullptr, nullptr);
        } else {
            rebuild_heatmap_bitmap(is_clicks);
            ID2D1Bitmap1* bmp = is_clicks ? click_heat_bmp_.Get() : move_heat_bmp_.Get();

            const float pad = 12.0f;
            const float avail_w = std::max(80.0f, (well.right - well.left) - pad * 2.0f);
            const float avail_h = std::max(45.0f, (well.bottom - well.top) - pad * 2.0f);
            float mon_h = avail_h;
            float mon_w = mon_h * (16.0f / 9.0f);
            if (mon_w > avail_w) {
                mon_w = avail_w;
                mon_h = mon_w * (9.0f / 16.0f);
            }
            const float mx = well.left + ((well.right - well.left) - mon_w) * 0.5f;
            const float my = well.top + ((well.bottom - well.top) - mon_h) * 0.5f;
            D2D1_RECT_F bezel = D2D1::RectF(mx, my, mx + mon_w, my + mon_h);
            D2D1_RECT_F screen = D2D1::RectF(bezel.left + 6.0f, bezel.top + 6.0f, bezel.right - 6.0f, bezel.bottom - 6.0f);

            brush_->SetColor(rgba(4, 7, 14, 0.96f));
            dc_->FillRoundedRectangle(D2D1::RoundedRect(bezel, 11.0f, 11.0f), brush_.Get());

            if (bmp) {
                dc_->PushAxisAlignedClip(screen, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                dc_->DrawBitmap(bmp, screen, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                dc_->PopAxisAlignedClip();
            }

            brush_->SetColor(rgba(186, 224, 255, 0.22f));
            dc_->DrawRoundedRectangle(inset_rrect(bezel, 11.0f, 1.1f), brush_.Get(), 1.1f);
        }
    }

    return hm.bottom + 8.0f;
}

float AppWindow::draw_page_guard(D2D1_RECT_F view, float y) {
    draw_text(L"Guard & Quotas", D2D1::RectF(view.left, y, view.right - 130.0f, y + 34.0f), fmt_h1_.Get(), kTextPrimary);
    draw_button(D2D1::RectF(view.right - 118.0f, y + 2.0f, view.right, y + 34.0f), L"Add Limit…", "gq_add", 1, [this]() { open_modal(ModalKind::NewQuota); });
    y += 48.0f;

    const int64_t now_s = now_epoch();
    if (utility_unlock_until_epoch_ > now_s) {
        const int rem_m = std::max(1, static_cast<int>((utility_unlock_until_epoch_ - now_s + 59) / 60));
        draw_inline_message(
            D2D1::RectF(view.left, y, view.right, y + 36.0f),
            L"Utility access unlocked (" + std::to_wstring(rem_m) + L" min remaining)", 3);
        y += 48.0f;
    }

    D2D1_RECT_F fgc = D2D1::RectF(view.left, y, view.right, y + 68.0f);
    draw_glass_card(fgc, 12.0f);
    draw_text(L"Active Window", D2D1::RectF(fgc.left + 16.0f, fgc.top + 10.0f, fgc.right - 220.0f, fgc.top + 28.0f), fmt_small_.Get(), kAccentCyan);
    const std::string right_meta = !live_snap_.domain.empty()
        ? (live_snap_.domain + "   " + live_fg_.exe_name)
        : live_fg_.exe_name;
    if (!right_meta.empty()) {
        draw_text(to_wide(right_meta), D2D1::RectF(fgc.right - 240.0f, fgc.top + 10.0f, fgc.right - 16.0f, fgc.top + 28.0f), fmt_mono_right_.Get(), kTextMuted);
    }
    const std::wstring fg_txt = to_wide(
        live_fg_.window_title.empty()
            ? (live_fg_.exe_name.empty() ? "Windows" : live_fg_.exe_name)
            : live_fg_.window_title);
    draw_text(fg_txt, D2D1::RectF(fgc.left + 16.0f, fgc.top + 32.0f, fgc.right - 16.0f, fgc.bottom - 10.0f), fmt_body_.Get(), kTextPrimary);
    y = fgc.bottom + 14.0f;

    const float qh = services_.empty() ? 156.0f : (54.0f + static_cast<float>(services_.size()) * 62.0f);
    D2D1_RECT_F qc = D2D1::RectF(view.left, y, view.right, y + qh);
    draw_glass_card(qc);
    draw_text(L"Daily Service Quotas", D2D1::RectF(qc.left + 16.0f, qc.top + 14.0f, qc.right - 130.0f, qc.top + 36.0f), fmt_h2_.Get(), kTextSecondary);
    draw_text(L"Resets at 04:00", D2D1::RectF(qc.right - 130.0f, qc.top + 14.0f, qc.right - 16.0f, qc.top + 36.0f), fmt_small_right_.Get(), kTextMuted);

    const std::string day_b = SqliteStore::compute_day_bucket(now_s, settings_.daily_reset_hour);
    if (services_.empty()) {
        draw_placeholder_message(
            D2D1::RectF(qc.left, qc.top + 38.0f, qc.right, qc.bottom - 6.0f),
            L"No service limits configured",
            L"Set a daily minute quota for distracting sites or apps.",
            L"Add Limit…", "gq_emp_add", [this]() { open_modal(ModalKind::NewQuota); });
    } else {
        float qy = qc.top + 46.0f;
        int row_idx = 0;
        for (const auto& g : services_) {
            // ZERO SQLite queries in render(): read cached DB seconds + live RAM delta!
            int64_t used_s = 0;
            if (auto it = service_used_sec_.find(g.id); it != service_used_sec_.end()) used_s = it->second;
            used_s += guard_engine_.open_span_extra_seconds(g.id, day_b);

            const bool always_blocked = (g.daily_limit_sec <= 0);
            const int used_m = static_cast<int>(used_s / 60);
            const int lim_m = std::max(0, g.daily_limit_sec / 60);
            const bool over = always_blocked || (used_s >= g.daily_limit_sec);
            D2D1_RECT_F r = D2D1::RectF(qc.left + 14.0f, qy, qc.right - 14.0f, qy + 54.0f);
            if (over) {
                draw_glass_well(r, true, kCornerRadius);
            } else if (row_idx % 2 == 1) {
                brush_->SetColor(kRowAltBg);
                dc_->FillRoundedRectangle(D2D1::RoundedRect(r, kCornerRadius, kCornerRadius), brush_.Get());
            } else {
                draw_glass_well(r, false, kCornerRadius);
            }

            const float right_res = 204.0f;
            draw_text(to_wide(g.name), D2D1::RectF(r.left + 14.0f, r.top + 6.0f, r.right - right_res, r.top + 24.0f), fmt_body_.Get(), kTextPrimary);
            draw_text(to_wide(g.links_summary), D2D1::RectF(r.left + 14.0f, r.top + 24.0f, r.right - right_res, r.top + 40.0f), fmt_small_.Get(), kTextMuted);

            // Subtle progress bar along row bottom
            D2D1_RECT_F bar = D2D1::RectF(r.left + 14.0f, r.bottom - 8.0f, r.right - right_res - 12.0f, r.bottom - 4.0f);
            brush_->SetColor(rgba(255, 255, 255, 0.07f));
            dc_->FillRoundedRectangle(D2D1::RoundedRect(bar, 2.0f, 2.0f), brush_.Get());
            const float ratio = always_blocked
                ? 1.0f
                : std::clamp(static_cast<float>(used_s) / static_cast<float>(std::max(1, g.daily_limit_sec)), 0.0f, 1.0f);
            if (ratio > 0.005f) {
                brush_->SetColor(over ? kAccentPink : kAccentMint);
                dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bar.left, bar.top, bar.left + (bar.right - bar.left) * ratio, bar.bottom), 2.0f, 2.0f), brush_.Get());
            }

            wchar_t ub[32]{};
            if (always_blocked) {
                wcscpy_s(ub, L"Blocked");
            } else {
                std::swprintf(ub, 32, L"%d / %d min", used_m, lim_m);
            }
            draw_text(ub, D2D1::RectF(r.right - right_res, r.top, r.right - 98.0f, r.bottom),
                      fmt_mono_right_.Get(), over ? kAccentPink : kAccentMint);

            draw_button_dyn(D2D1::RectF(r.right - 92.0f, r.top + 12.0f, r.right - 44.0f, r.bottom - 12.0f), L"Edit", "qe_" + g.id, 0, [this, copy = g]() {
                open_edit_quota(copy);
            });
            draw_button_dyn(D2D1::RectF(r.right - 38.0f, r.top + 12.0f, r.right - 8.0f, r.bottom - 12.0f), L"×", "qd_" + g.id, 6, [this, copy = g]() {
                undo_kind_ = UndoKind::ServiceGroup;
                undo_service_ = copy;
                db_.delete_service_group(copy.id);
                reload_cache();
                show_toast(L"Service limit deleted", /*with_undo=*/true);
            });
            qy += 62.0f;
            ++row_idx;
        }
    }
    y = qc.bottom + 14.0f;

    D2D1_RECT_F tc = D2D1::RectF(view.left, y, view.right, y + (guard_test_result_.empty() ? 108.0f : 144.0f));
    draw_glass_card(tc);
    draw_text(L"Test Rule Matching", D2D1::RectF(tc.left + 16.0f, tc.top + 12.0f, tc.left + 210.0f, tc.top + 34.0f), fmt_h2_.Get(), kTextSecondary);
    const std::wstring ai_stat = (gemini_key_available_ ? L"Local rules & Gemini" : L"Local rules & quotas") +
                                 (guard_cache_.size() > 0 ? (L"  (" + std::to_wstring(guard_cache_.size()) + L" cached)") : L"");
    draw_text(ai_stat, D2D1::RectF(tc.left + 214.0f, tc.top + 12.0f, tc.right - 16.0f, tc.top + 34.0f), fmt_small_right_.Get(), kTextMuted);

    draw_text_input(D2D1::RectF(tc.left + 16.0f, tc.top + 44.0f, tc.right - 108.0f, tc.top + 78.0f),
                    TextFieldId::GuardTestInput, in_guard_test_, L"Enter an app, domain, or window title (e.g. discord.exe or x.com)");
    draw_button(D2D1::RectF(tc.right - 100.0f, tc.top + 44.0f, tc.right - 16.0f, tc.top + 78.0f), L"Check", "gt_chk", 0, [this]() {
        run_guard_rule_tester();
    });
    if (!guard_test_result_.empty()) {
        draw_inline_message(D2D1::RectF(tc.left + 16.0f, tc.top + 90.0f, tc.right - 16.0f, tc.bottom - 14.0f),
                            guard_test_result_, guard_test_allowed_ ? 3 : 2);
    }
    return tc.bottom + 8.0f;
}

float AppWindow::draw_page_settings(D2D1_RECT_F view, float y) {
    draw_text(L"Settings", D2D1::RectF(view.left, y, view.right - 140.0f, y + 34.0f), fmt_h1_.Get(), kTextPrimary);
    if (settings_.close_to_tray) {
        draw_button(D2D1::RectF(view.right - 128.0f, y + 2.0f, view.right, y + 34.0f), L"Hide to Tray", "st_tray", 0, [this]() { hide_to_tray(); });
    }
    y += 42.0f;

    const float rh = 48.0f;
    const float rstep = 54.0f;
    D2D1_RECT_F card = D2D1::RectF(view.left, y, view.right, y + 28.0f + rstep * 8.0f - 6.0f);
    draw_glass_card(card);
    const float l = card.left + 14.0f, r = card.right - 14.0f;
    float ry = card.top + 14.0f;

    draw_toggle_row(D2D1::RectF(l, ry, r, ry + rh), L"Show corner sightline pill", L"Show a compact pill when a block is active or starts within 5 minutes", settings_.sightline_enabled, "st_sg", [this]() {
        settings_.sightline_enabled = !settings_.sightline_enabled;
        persist_settings();
    }); ry += rstep;
    draw_toggle_row(D2D1::RectF(l, ry, r, ry + rh), L"Break through fullscreen apps", L"Play a 5-second warm pad heads-up before showing a reminder over fullscreen windows", settings_.fullscreen_breakthrough, "st_fs", [this]() {
        settings_.fullscreen_breakthrough = !settings_.fullscreen_breakthrough;
        persist_settings();
    }); ry += rstep;
    draw_toggle_row(D2D1::RectF(l, ry, r, ry + rh), L"Keep running in system tray when closed", L"Keep reminders and timers active in the background with zero rendering", settings_.close_to_tray, "st_ctray", [this]() {
        settings_.close_to_tray = !settings_.close_to_tray;
        if (settings_.close_to_tray) init_tray_icon();
        else remove_tray_icon();
        persist_settings();
    }); ry += rstep;
    draw_toggle_row(D2D1::RectF(l, ry, r, ry + rh), L"Track active apps and websites", L"Record local window, website, and away timeline; private windows are skipped", settings_.activity_tracking_enabled, "st_act", [this]() {
        settings_.activity_tracking_enabled = !settings_.activity_tracking_enabled;
        if (settings_.activity_tracking_enabled && !qa_mode_) activity_watcher_.start(hwnd_, kMsgActivityChg, kMsgBrowserAct, true);
        else activity_watcher_.stop();
        persist_settings();
    }); ry += rstep;
    draw_toggle_row(D2D1::RectF(l, ry, r, ry + rh), L"Enforce service limits and focus blocking", L"Blur and mute blocked apps (or per-tab via the browser extension) with the Guard shield", settings_.guard_enforcement_enabled, "st_grd", [this]() {
        settings_.guard_enforcement_enabled = !settings_.guard_enforcement_enabled;
        if (!settings_.guard_enforcement_enabled) {
            guard_overlay_.dismiss();
            audio_muter_.unmute_all();
        }
        persist_settings();
    }); ry += rstep;
    draw_toggle_row(D2D1::RectF(l, ry, r, ry + rh), L"Track keyboard and mouse statistics", L"Count aggregate key presses and mouse distance; automatically paused in password managers", telemetry_enabled_, "st_tel", [this]() {
        telemetry_enabled_ = !telemetry_enabled_;
        if (telemetry_enabled_) win_tel_.start(hinst_);
        else win_tel_.stop();
    }); ry += rstep;

    {
        D2D1_RECT_F cr = D2D1::RectF(l, ry, r, ry + rh);
        draw_glass_well(cr, false, 10.0f);
        draw_text(L"Mouse sensor sensitivity", D2D1::RectF(cr.left + 14.0f, cr.top + 6.0f, cr.right - 134.0f, cr.top + 25.0f), fmt_body_.Get(), kTextPrimary);
        const std::wstring cur_cpi = std::to_wstring(static_cast<int>(std::round(settings_.mouse_cpi))) + L" DPI";
        draw_text(cur_cpi, D2D1::RectF(cr.left + 14.0f, cr.top + 25.0f, cr.right - 134.0f, cr.bottom - 5.0f), fmt_small_.Get(), kTextMuted);
        draw_button(D2D1::RectF(cr.right - 118.0f, cr.top + 9.0f, cr.right - 12.0f, cr.bottom - 9.0f), L"Calibrate…", "st_mcal", 0, [this]() {
            open_modal(ModalKind::CalibrateMouse);
        });
    }
    ry += rstep;
    {
        D2D1_RECT_F dr = D2D1::RectF(l, ry, r, ry + rh);
        draw_glass_well(dr, false, 10.0f);
        draw_text(L"Local data", D2D1::RectF(dr.left + 14.0f, dr.top + 6.0f, dr.right - 156.0f, dr.top + 25.0f), fmt_body_.Get(), kTextPrimary);
        draw_text(L"Blocks, habits, shelves, quotas, activity, and statistics", D2D1::RectF(dr.left + 14.0f, dr.top + 25.0f, dr.right - 156.0f, dr.bottom - 5.0f), fmt_small_.Get(), kTextMuted);
        draw_button(D2D1::RectF(dr.right - 144.0f, dr.top + 9.0f, dr.right - 12.0f, dr.bottom - 9.0f), L"Delete All Data…", "st_clr", 6, [this]() {
            open_modal(ModalKind::ConfirmClearData);
        });
    }

    return card.bottom + 8.0f;
}

} // namespace lucent::win
