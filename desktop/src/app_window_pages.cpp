#include "app_window_internal.hpp"

#include <cstring>

namespace lucent::win {

using namespace lucent::ui::theme;
using namespace lucent::win::detail;
// ============================================================================
// PAGES 1..6 (KDE HIG Compliant Responsive Layout, Zero Allocations)
// ============================================================================

namespace {

// A page header button ending at `right`, vertically centered on the page title row at `y`.
D2D1_RECT_F header_button(float right, float y, float w) noexcept {
    const float top = y + (kPageHeaderH - kButtonH) * 0.5f;
    return D2D1::RectF(right - w, top, right, top + kButtonH);
}

// Where page content starts below a page title row at `y`.
float below_page_header(float y) noexcept {
    return y + kPageHeaderH + kSectionSpacing;
}

} // namespace

float AppWindow::draw_page_today(D2D1_RECT_F view, float y) {
    const float w = view.right - view.left;
    const auto& sess = sched_.session();

    const bool has_hero_actions = (sess.active || !settings_.off_duty);
    // Hero rhythm: badge, title, subtitle, progress, then trailing actions; 18 padding on every side
    const float hero_h = has_hero_actions ? 174.0f : 128.0f;
    D2D1_RECT_F hero = D2D1::RectF(view.left, y, view.right, y + hero_h);
    draw_glass_card(hero);

    const float hl = hero.left + kCardPadding;
    const float hr = hero.right - kCardPadding;

    if (settings_.off_duty) {
        draw_pill(D2D1::RectF(hl, hero.top + 18.0f, hl + 88.0f, hero.top + 38.0f), L"Off-Duty", rgba(48, 208, 172, 0.22f), kAccentMint);
        draw_text(L"Off-Duty Mode", D2D1::RectF(hl, hero.top + 46.0f, hr - 124.0f, hero.top + 74.0f), fmt_h1_.Get(), kTextPrimary);
        draw_text(L"Remaining work is parked for tomorrow.", D2D1::RectF(hl, hero.top + 76.0f, hr, hero.top + 96.0f), fmt_small_.Get(), kTextSecondary);
        draw_button(D2D1::RectF(hr - 116.0f, hero.top + 13.0f, hr, hero.top + 13.0f + kRowButtonH), L"Resume Focus", "td_unoff", 0, [this]() {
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
        const float ctl_top = hero.top + 60.0f;
        draw_button(D2D1::RectF(hr - 172.0f, ctl_top, hr - 92.0f - kMediumSpacing, ctl_top + kRowButtonH), sess.running ? L"Pause" : L"Resume", "t_pr", 0, [this]() {
            if (sched_.session().running) sched_.pause();
            else sched_.resume();
            refresh_sightline();
        });
        draw_button(D2D1::RectF(hr - 92.0f, ctl_top, hr, ctl_top + kRowButtonH), L"Adjust…", "t_stuck", 0, [this]() { open_modal(ModalKind::BarrierTriage); });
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
        const float by = hero.top + 124.0f;
        float rx = hr;
        auto place_right_btn = [&](float bw, const std::wstring& lbl, const char* id, int st, std::function<void()> fn) {
            draw_button(D2D1::RectF(rx - bw, by, rx, by + kButtonH), lbl, id, st, std::move(fn));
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
                sched_.complete_active(now_epoch());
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
    const std::string today_bucket = sched_.day_bucket(now_s);
    std::vector<TaskBlock> todays_tasks;
    todays_tasks.reserve(tasks_.size());
    for (const auto& t : tasks_) {
        if (t.active || task_scheduled_on_wday(t, today_wday)) {
            todays_tasks.push_back(t);
        }
    }

    const float left_r = two_col ? std::floor(view.left + w * 0.58f - kSectionSpacing * 0.5f) : view.right;
    const float blocks_h = todays_tasks.empty() ? 156.0f : list_card_height(todays_tasks.size(), kRowH);
    D2D1_RECT_F bc = D2D1::RectF(view.left, y, left_r, y + blocks_h);
    draw_glass_card(bc);
    draw_text(L"Today’s Blocks", card_title_band(bc, bc.left + kCardPadding, bc.right - 116.0f), fmt_h2_.Get(), kTextPrimary);
    if (!todays_tasks.empty()) {
        const D2D1_RECT_F band = card_title_band(bc, bc.left, bc.right);
        draw_button(centered_in_row(band, bc.right - kCardPadding, 92.0f, kRowButtonH), L"New Block…", "td_addb", 0, [this]() { open_modal(ModalKind::NewBlock); });
    }

    if (todays_tasks.empty()) {
        draw_placeholder_message(
            D2D1::RectF(bc.left, bc.top + 40.0f, bc.right, bc.bottom - 8.0f),
            L"No blocks scheduled for today",
            L"Create a time block to receive an on-time reminder.",
            L"New Block…", "td_emp_add", [this]() { open_modal(ModalKind::NewBlock); });
    } else {
        float ty = bc.top + kCardHeaderH;
        int row_idx = 0;
        for (const auto& t : todays_tasks) {
            const bool done_today = task_completed_for_day(t, today_bucket);
            D2D1_RECT_F rw = D2D1::RectF(bc.left + kCardPadding, ty, bc.right - kCardPadding, ty + kRowH);
            if (t.active) {
                draw_glass_well(rw, true, kCornerRadius);
            } else if (row_idx % 2 == 1) {
                brush_->SetColor(kRowAltBg);
                dc_->FillRoundedRectangle(D2D1::RoundedRect(rw, kCornerRadius, kCornerRadius), brush_.Get());
            } else {
                draw_glass_well(rw, false, kCornerRadius);
            }
            D2D1_COLOR_F col = done_today ? kTextMuted : (t.active ? kTextPrimary : kTextSecondary);
            // Trailing controls, right to left: [Edit][5 min][Start] or [Active][Edit]
            const float x_end = rw.right - kRowPadX;
            const D2D1_RECT_F last_btn = centered_in_row(rw, x_end, 58.0f, kRowButtonH);
            const D2D1_RECT_F mid_btn = centered_in_row(rw, last_btn.left - kRowBtnGap, 54.0f, kRowButtonH);
            const D2D1_RECT_F first_btn = centered_in_row(rw, mid_btn.left - kRowBtnGap, 48.0f, kRowButtonH);
            const D2D1_RECT_F edit_only = centered_in_row(rw, x_end, 48.0f, kRowButtonH);
            const D2D1_RECT_F active_pill = centered_in_row(rw, edit_only.left - kRowBtnGap, 56.0f, kPillH);
            const float title_r = (done_today ? edit_only.left : (t.active ? active_pill.left : first_btn.left)) - kLargeSpacing;

            draw_text(to_wide(t.start_time), D2D1::RectF(rw.left + kRowPadX, rw.top, rw.left + 58.0f, rw.bottom), fmt_mono_.Get(), kTextMuted);
            draw_text(to_wide(t.title + (done_today ? " ✓" : "")), D2D1::RectF(rw.left + 62.0f, rw.top, title_r, rw.bottom),
                      t.active ? fmt_body_bold_.Get() : fmt_body_.Get(), col);
            if (!done_today && t.active) {
                draw_pill(active_pill, L"Active", rgba(84, 174, 255, 0.20f), kAccentCyan);
                draw_button_dyn(edit_only, L"Edit", "te_" + t.id, 0, [this, copy = t]() {
                    open_edit_task(copy);
                });
            } else if (!done_today) {
                draw_button_dyn(first_btn, L"Edit", "te_" + t.id, 0, [this, copy = t]() {
                    open_edit_task(copy);
                });
                draw_button_dyn(mid_btn, L"5 min", "t5_" + t.id, 0, [this, tid = t.id, target = t.launch_target]() {
                    sched_.start_task(tid, true, now_epoch());
                    settings_.off_duty = false;
                    if (!target.empty()) PlatformWin::launch_target(target);
                    reload_cache();
                });
                draw_button_dyn(last_btn, L"Start", "tg_" + t.id, 0, [this, tid = t.id, target = t.launch_target]() {
                    sched_.start_task(tid, false, now_epoch());
                    settings_.off_duty = false;
                    if (!target.empty()) PlatformWin::launch_target(target);
                    reload_cache();
                });
            } else {
                draw_button_dyn(edit_only, L"Edit", "te_" + t.id, 0, [this, copy = t]() {
                    open_edit_task(copy);
                });
            }
            ty += kRowH + kRowGap;
            ++row_idx;
        }
    }

    float max_y = bc.bottom;

    if (show_sugg_card) {
        const float sx_l = two_col ? (left_r + kSectionSpacing) : view.left;
        const float sy_t = two_col ? y : (bc.bottom + kSectionSpacing);
        const float sug_h = suggestion_hidden_ ? 94.0f : 150.0f;
        D2D1_RECT_F sc = D2D1::RectF(sx_l, sy_t, view.right, sy_t + sug_h);
        draw_glass_card(sc);
        const float sl = sc.left + kCardPadding;
        const float sr = sc.right - kCardPadding;
        if (suggestion_hidden_) {
            draw_text(L"Free Time", card_title_band(sc, sl, sr), fmt_h2_.Get(), kAccentMint);
            draw_button(D2D1::RectF(sl, sc.bottom - kCardPadding - kButtonH, sl + 138.0f, sc.bottom - kCardPadding), L"Show Suggestion", "sg_sh", 0, [this]() { suggestion_hidden_ = false; });
        } else {
            const auto& item = *picked;
            draw_text(settings_.off_duty ? L"Optional Activity" : L"Free-Time Suggestion",
                      D2D1::RectF(sl, sc.top + 14.0f, sr - 66.0f, sc.top + 32.0f), fmt_small_.Get(), kAccentAmber);
            draw_text(to_wide(std::to_string(item.est_minutes) + " min"),
                      D2D1::RectF(sr - 66.0f, sc.top + 14.0f, sr, sc.top + 32.0f), fmt_mono_right_.Get(), kTextMuted);
            if (!item.progress_cursor.empty()) {
                const float pw = std::clamp(static_cast<float>(item.progress_cursor.size()) * 7.2f + 18.0f, 48.0f, 92.0f);
                draw_text(to_wide(item.title), D2D1::RectF(sl, sc.top + 36.0f, sr - pw - kLargeSpacing, sc.top + 62.0f), fmt_h2_.Get(), kTextPrimary);
                draw_pill(D2D1::RectF(sr - pw, sc.top + 39.0f, sr, sc.top + 39.0f + kPillH),
                          to_wide(item.progress_cursor), rgba(84, 174, 255, 0.16f), kAccentCyan);
            } else {
                draw_text(to_wide(item.title), D2D1::RectF(sl, sc.top + 36.0f, sr, sc.top + 62.0f), fmt_h2_.Get(), kTextPrimary);
            }
            if (!item.tiny_action.empty()) {
                draw_text(to_wide(item.tiny_action),
                          D2D1::RectF(sl, sc.top + 64.0f, sr, sc.top + 84.0f), fmt_small_.Get(), kTextMuted);
            }

            const float sby = sc.bottom - kCardPadding - kButtonH;
            float sbx = sl;
            draw_button(D2D1::RectF(sbx, sby, sbx + 78.0f, sby + kButtonH), L"Open", "sg_go", 0, [this, item]() {
                const LifeBucket bkt = (item.kind == ShelfKind::Pending) ? LifeBucket::Work
                    : (item.kind == ShelfKind::Hobby ? LifeBucket::Hobby : LifeBucket::Fun);
                sched_.start_ad_hoc(item.title, item.tiny_action, item.launch_target, bkt,
                                    Strictness::L1_Gentle, item.est_minutes, settings_.default_pad, false, now_epoch(), "shelf");
                if (!item.launch_target.empty()) PlatformWin::launch_target(item.launch_target);
                refresh_sightline();
            }); sbx += 78.0f + kMediumSpacing;
            draw_button(D2D1::RectF(sbx, sby, sbx + 58.0f, sby + kButtonH), L"5 min", "sg_5", 0, [this, item]() {
                const LifeBucket bkt = (item.kind == ShelfKind::Pending) ? LifeBucket::Work
                    : (item.kind == ShelfKind::Hobby ? LifeBucket::Hobby : LifeBucket::Fun);
                sched_.start_ad_hoc(item.title, item.tiny_action, item.launch_target, bkt,
                                    Strictness::L1_Gentle, 5, settings_.default_pad, true, now_epoch(), "shelf");
                if (!item.launch_target.empty()) PlatformWin::launch_target(item.launch_target);
                refresh_sightline();
            }); sbx += 58.0f + kMediumSpacing;
            draw_button(D2D1::RectF(sbx, sby, sbx + kButtonH + 4.0f, sby + kButtonH), L"↻", "sg_nx", 0, [this]() { ++suggestion_idx_; });
            draw_button(D2D1::RectF(sr - 68.0f, sby, sr, sby + kButtonH), L"Hide", "sg_no", 0, [this]() { suggestion_hidden_ = true; });
        }
        max_y = std::max(max_y, sc.bottom);
    }

    return max_y + 8.0f;
}

float AppWindow::draw_page_schedule(D2D1_RECT_F view, float y) {
    draw_text(L"Schedule & Habits", D2D1::RectF(view.left, y, view.right - 236.0f, y + kPageHeaderH), fmt_h1_.Get(), kTextPrimary);
    draw_button(header_button(view.right - 110.0f - kMediumSpacing, y, 110.0f), L"New Habit…", "sc_nh", 0, [this]() { open_modal(ModalKind::NewHabit); });
    draw_button(header_button(view.right, y, 110.0f), L"New Block…", "sc_nb", 1, [this]() { open_modal(ModalKind::NewBlock); });
    y = below_page_header(y);

    // Row trailing controls, right to left: [×][♪][Edit][Start | Active]
    struct RowCtl { D2D1_RECT_F del, play, edit, start; float text_r; };
    auto row_controls = [](D2D1_RECT_F r, bool with_start) {
        RowCtl c{};
        c.del = centered_in_row(r, r.right - kRowPadX, kRowButtonH, kRowButtonH);
        c.play = centered_in_row(r, c.del.left - kRowBtnGap, 34.0f, kRowButtonH);
        c.edit = centered_in_row(r, c.play.left - kRowBtnGap, 48.0f, kRowButtonH);
        c.start = centered_in_row(r, c.edit.left - kRowBtnGap, 56.0f, kRowButtonH);
        c.text_r = (with_start ? c.start.left : c.edit.left) - kLargeSpacing;
        return c;
    };

    const float blocks_h = tasks_.empty() ? 156.0f : list_card_height(tasks_.size(), kRowTallH);
    D2D1_RECT_F bc = D2D1::RectF(view.left, y, view.right, y + blocks_h);
    draw_glass_card(bc);
    draw_text(L"Time Blocks", card_title_band(bc, bc.left + kCardPadding, bc.right - kCardPadding), fmt_h2_.Get(), kTextSecondary);

    if (tasks_.empty()) {
        draw_placeholder_message(
            D2D1::RectF(bc.left, bc.top + 40.0f, bc.right, bc.bottom - 8.0f),
            L"No scheduled blocks",
            L"Add a time block with an optional first step and target link.",
            L"New Block…", "sc_emp_b", [this]() { open_modal(ModalKind::NewBlock); });
    } else {
        float ty = bc.top + kCardHeaderH;
        int row_idx = 0;
        const std::string today_bucket = sched_.day_bucket(now_epoch());
        for (const auto& t : tasks_) {
            const bool done_today = task_completed_for_day(t, today_bucket);
            D2D1_RECT_F r = D2D1::RectF(bc.left + kCardPadding, ty, bc.right - kCardPadding, ty + kRowTallH);
            const RowCtl ctl = row_controls(r, true);
            if (t.active) {
                draw_glass_well(r, true, kCornerRadius);
            } else if (row_idx % 2 == 1) {
                brush_->SetColor(kRowAltBg);
                dc_->FillRoundedRectangle(D2D1::RoundedRect(r, kCornerRadius, kCornerRadius), brush_.Get());
            } else {
                draw_glass_well(r, false, kCornerRadius);
            }
            draw_text(to_wide(t.start_time), D2D1::RectF(r.left + kRowPadX, r.top + 7.0f, r.left + 64.0f, r.top + 27.0f), fmt_mono_.Get(), kTextSecondary);
            draw_text(to_wide(std::to_string(t.duration_minutes) + " min"), D2D1::RectF(r.left + kRowPadX, r.top + 27.0f, r.left + 64.0f, r.bottom - 6.0f), fmt_small_.Get(), kTextMuted);
            draw_text(to_wide(t.title + (done_today ? " ✓" : "")), D2D1::RectF(r.left + 72.0f, r.top + 7.0f, ctl.text_r, r.top + 27.0f),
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
                      D2D1::RectF(r.left + 72.0f, r.top + 27.0f, ctl.text_r, r.bottom - 6.0f), fmt_small_.Get(), kTextMuted);

            if (t.active && !done_today) {
                draw_pill(centered_in_row(r, ctl.start.right, ctl.start.right - ctl.start.left, kPillH),
                          L"Active", rgba(84, 174, 255, 0.20f), kAccentCyan);
            } else {
                draw_button_dyn(ctl.start, L"Start", "sb_go_" + t.id, 0, [this, tid = t.id, target = t.launch_target]() {
                    sched_.start_task(tid, false, now_epoch());
                    settings_.off_duty = false;
                    if (!target.empty()) PlatformWin::launch_target(target);
                    reload_cache();
                    switch_page(NavPage::Today);
                });
            }
            draw_button_dyn(ctl.edit, L"Edit", "sb_ed_" + t.id, 0, [this, copy = t]() {
                open_edit_task(copy);
            });
            draw_button_dyn(ctl.play, L"♪", "sb_pl_" + t.id, 0, [this, p = t.pad]() { play_pad_preview(p); });
            draw_button_dyn(ctl.del, L"×", "sb_dl_" + t.id, 6, [this, copy = t]() {
                delete_with_undo(L"Block deleted",
                    [this, id = copy.id]() { db_.delete_task(id); reload_cache(); },
                    [this, copy]() { db_.upsert_task(copy); reload_cache(); });
            });
            ty += kRowTallH + kRowGap;
            ++row_idx;
        }
    }
    y = bc.bottom + kSectionSpacing;

    const float hab_h = habits_.empty() ? 156.0f : list_card_height(habits_.size(), kRowTallH);
    D2D1_RECT_F hc = D2D1::RectF(view.left, y, view.right, y + hab_h);
    draw_glass_card(hc);
    draw_text(L"Event-Anchored Habits", card_title_band(hc, hc.left + kCardPadding, hc.right - kCardPadding), fmt_h2_.Get(), kTextSecondary);

    if (habits_.empty()) {
        draw_placeholder_message(
            D2D1::RectF(hc.left, hc.top + 40.0f, hc.right, hc.bottom - 8.0f),
            L"No event-anchored habits",
            L"Trigger brief reminders on system unlock, idle return, or after a focus block.",
            L"New Habit…", "sc_emp_h", [this]() { open_modal(ModalKind::NewHabit); });
    } else {
        float hy = hc.top + kCardHeaderH;
        int row_idx = 0;
        for (const auto& h : habits_) {
            D2D1_RECT_F r = D2D1::RectF(hc.left + kCardPadding, hy, hc.right - kCardPadding, hy + kRowTallH);
            const RowCtl ctl = row_controls(r, false);
            if (row_idx % 2 == 1) {
                brush_->SetColor(kRowAltBg);
                dc_->FillRoundedRectangle(D2D1::RoundedRect(r, kCornerRadius, kCornerRadius), brush_.Get());
            } else {
                draw_glass_well(r, false, kCornerRadius);
            }
            draw_text(to_wide(trigger_type_label(h.trigger_type)), D2D1::RectF(r.left + kRowPadX, r.top, r.left + 114.0f, r.bottom), fmt_mono_.Get(), kAccentMint);
            if (h.tiny_action.empty()) {
                draw_text(to_wide(h.title), D2D1::RectF(r.left + 122.0f, r.top, ctl.text_r, r.bottom), fmt_body_.Get(), kTextPrimary);
            } else {
                draw_text(to_wide(h.title), D2D1::RectF(r.left + 122.0f, r.top + 7.0f, ctl.text_r, r.top + 27.0f), fmt_body_.Get(), kTextPrimary);
                draw_text(to_wide(h.tiny_action), D2D1::RectF(r.left + 122.0f, r.top + 27.0f, ctl.text_r, r.bottom - 6.0f), fmt_small_.Get(), kTextMuted);
            }

            draw_button_dyn(ctl.edit, L"Edit", "sh_ed_" + h.id, 0, [this, copy = h]() {
                open_edit_habit(copy);
            });
            draw_button_dyn(ctl.play, L"♪", "sh_pl_" + h.id, 0, [this, p = h.pad]() { play_pad_preview(p); });
            draw_button_dyn(ctl.del, L"×", "sh_dl_" + h.id, 6, [this, copy = h]() {
                delete_with_undo(L"Habit deleted",
                    [this, id = copy.id]() { db_.delete_habit(id); reload_cache(); },
                    [this, copy]() { db_.upsert_habit(copy); reload_cache(); });
            });
            hy += kRowTallH + kRowGap;
            ++row_idx;
        }
    }
    return hc.bottom + 8.0f;
}

float AppWindow::draw_page_shelves(D2D1_RECT_F view, float y) {
    draw_text(L"Personal Shelves", D2D1::RectF(view.left, y, view.right - 126.0f, y + kPageHeaderH), fmt_h1_.Get(), kTextPrimary);
    draw_button(header_button(view.right, y, 114.0f), L"Add Item…", "sh_new", 1, [this]() { open_modal(ModalKind::NewShelfItem); });
    y = below_page_header(y);

    const wchar_t* tabs[4] = {L"Pending", L"To-Watch", L"To-Play", L"Hobbies"};
    draw_segmented(D2D1::RectF(view.left, y, view.right, y + kButtonH), {tabs[0], tabs[1], tabs[2], tabs[3]},
                   shelf_tab_, "sht_", [this](int i) { shelf_tab_ = i; }, kMediumSpacing);
    y += kButtonH + kSectionSpacing;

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
        draw_glass_card(card);
        const bool has_prog = (it.kind == ShelfKind::ToWatch || !it.progress_cursor.empty());

        // Trailing controls, right to left: [×][Edit][Open][5 min][+1]
        const D2D1_RECT_F del_r = centered_in_row(card, card.right - kCardPadding, kRowButtonH, kRowButtonH);
        const D2D1_RECT_F edit_r = centered_in_row(card, del_r.left - kRowBtnGap, 48.0f, kRowButtonH);
        const D2D1_RECT_F open_r = centered_in_row(card, edit_r.left - kRowBtnGap, 64.0f, kRowButtonH);
        const D2D1_RECT_F five_r = centered_in_row(card, open_r.left - kRowBtnGap, 54.0f, kRowButtonH);
        const D2D1_RECT_F inc_r = centered_in_row(card, five_r.left - kRowBtnGap, 42.0f, kRowButtonH);
        const float content_r = (has_prog ? inc_r.left : five_r.left) - kLargeSpacing;
        const float cl = card.left + kCardPadding;

        if (!it.progress_cursor.empty()) {
            const float pw = std::clamp(static_cast<float>(it.progress_cursor.size()) * 7.2f + 18.0f, 48.0f, 92.0f);
            draw_text(to_wide(it.title), D2D1::RectF(cl, card.top + 11.0f, content_r - pw - kLargeSpacing, card.top + 35.0f), fmt_h2_.Get(), kTextPrimary);
            draw_pill(D2D1::RectF(content_r - pw, card.top + 13.0f, content_r, card.top + 13.0f + kPillH),
                      to_wide(it.progress_cursor), rgba(84, 174, 255, 0.16f), kAccentCyan);
        } else {
            draw_text(to_wide(it.title), D2D1::RectF(cl, card.top + 11.0f, content_r, card.top + 35.0f), fmt_h2_.Get(), kTextPrimary);
        }
        draw_text(to_wide(std::to_string(it.est_minutes) + " min"),
                  D2D1::RectF(cl, card.top + 36.0f, cl + 54.0f, card.bottom - 10.0f), fmt_mono_.Get(), kTextMuted);
        if (!it.tiny_action.empty()) {
            draw_text(to_wide(it.tiny_action),
                      D2D1::RectF(cl + 58.0f, card.top + 36.0f, content_r, card.bottom - 10.0f), fmt_small_.Get(), kTextMuted);
        }

        draw_button_dyn(del_r, L"×", "sd_" + it.id, 6, [this, copy = it]() {
            delete_with_undo(L"Item removed from shelf",
                [this, id = copy.id]() { db_.delete_shelf_item(id); reload_cache(); },
                [this, copy]() { db_.upsert_shelf_item(copy); reload_cache(); });
        });
        draw_button_dyn(edit_r, L"Edit", "se_" + it.id, 0, [this, copy = it]() {
            open_edit_shelf(copy);
        });
        draw_button_dyn(open_r, L"Open", "sl_" + it.id, 0, [this, it]() {
            if (it.launch_target.empty()) show_toast(L"No link or file configured for this item.");
            else if (!PlatformWin::launch_target(it.launch_target)) show_toast(L"Could not open target. Check the path or address.");
        });
        draw_button_dyn(five_r, L"5 min", "s5_" + it.id, 0, [this, it]() {
            const LifeBucket bkt = (it.kind == ShelfKind::Pending) ? LifeBucket::Work
                : (it.kind == ShelfKind::Hobby ? LifeBucket::Hobby : LifeBucket::Fun);
            sched_.start_ad_hoc(it.title, it.tiny_action, it.launch_target, bkt,
                                Strictness::L1_Gentle, 5, settings_.default_pad, true, now_epoch(), "shelf");
            if (!it.launch_target.empty()) PlatformWin::launch_target(it.launch_target);
            refresh_sightline();
            switch_page(NavPage::Today);
        });
        if (has_prog) {
            draw_button_dyn(inc_r, L"+1", "sp_" + it.id, 0, [this, sid = it.id, title = it.title]() {
                const std::string nxt = db_.advance_shelf_progress(sid);
                const int64_t now_s = now_epoch();
                db_.add_milestone_event(MilestoneEvent{
                    0, sched_.day_bucket(now_s),
                    now_s, "shelf_progress", title, nxt
                });
                reload_cache();
                show_toast(L"Updated to " + to_wide(nxt));
            });
        }
        y = card.bottom + kSectionSpacing;
    }
    return y - kSectionSpacing + 8.0f;
}

float AppWindow::draw_page_stats(D2D1_RECT_F view, float y) {
    const float w = view.right - view.left;
    draw_text(L"Statistics", D2D1::RectF(view.left, y, view.left + 150.0f, y + kPageHeaderH), fmt_h1_.Get(), kTextPrimary);

    // Trailing header actions, right to left, kMediumSpacing apart
    float hx = view.right;
    auto header_action = [&](float bw, const wchar_t* lbl, const char* id, int style, std::function<void()> fn) {
        draw_button(header_button(hx, y, bw), lbl, id, style, std::move(fn));
        hx -= bw + kMediumSpacing;
    };
    auto copy_digest = [this]() {
        if (PlatformWin::copy_to_clipboard(hwnd_, build_real_coach_digest())) show_toast(L"Coach digest copied to clipboard");
    };
    header_action(118.0f, L"Copy Digest", "st_cpy", 1, copy_digest);
    if (stats_mode_ == 0) {
        header_action(84.0f, L"Goals…", "st_gls", 0, [this]() { open_modal(ModalKind::ProgressGoals); });
    } else if (stats_mode_ == 1) {
        header_action(108.0f, L"Categories…", "st_cat", 0, [this]() { open_modal(ModalKind::CategoryRules); });
        if (w >= 620.0f) {
            header_action(82.0f, L"Export…", "st_exp", 0, [this]() { export_activity_file(); });
            header_action(82.0f, L"Import…", "st_imp", 0, [this]() { import_activitywatch_file(); });
        }
    } else {
        header_action(98.0f, L"Calibrate…", "st_cal", 0, [this]() { open_modal(ModalKind::CalibrateMouse); });
    }
    y = below_page_header(y);

    // Row 2: Segmented mode switcher (Progress | Activity | Input) on left; range selector on right
    constexpr float kSegGap = 6.0f;
    draw_segmented(D2D1::RectF(view.left, y, view.left + 88.0f + 84.0f + 68.0f + 2.0f * kSegGap, y + kButtonH), {L"Progress", L"Activity", L"Input"},
                   stats_mode_, "st_m", [this](int i) {
        stats_mode_ = i;
        if (i == 0) refresh_progress_summary();
        else if (i == 1) refresh_activity_summary();
    }, kSegGap, {88.0f, 84.0f, 68.0f});

    if (stats_mode_ == 0 || stats_mode_ == 1) {
        constexpr float kRangesW = 64.0f + 68.0f + 74.0f + 48.0f + 3.0f * kSegGap;
        const bool wrap_ranges = (w < 544.0f);
        if (wrap_ranges) y += kButtonH + kMediumSpacing;
        const float rl = wrap_ranges ? view.left : (view.right - kRangesW);
        draw_segmented(D2D1::RectF(rl, y, rl + kRangesW, y + kButtonH), {L"Today", L"7 Days", L"30 Days", L"All"},
                       stats_range_, "sr_", [this](int i) {
            stats_range_ = i;
            refresh_progress_summary();
            refresh_activity_summary();
        }, kSegGap, {64.0f, 68.0f, 74.0f, 48.0f});
    }
    y += kButtonH + kSectionSpacing;

    switch (stats_mode_) {
    case 0:  return draw_stats_progress(view, y);
    case 1:  return draw_stats_activity(view, y);
    default: return draw_stats_input(view, y);
    }
}

namespace {

// One day of chosen time. Focus time not attributed to a bucket by activity tracking counts as Work.
struct ChosenSplit {
    int64_t work = 0;
    int64_t hobby = 0;
    int64_t fun = 0;
    int64_t total() const noexcept { return work + hobby + fun; }
};

ChosenSplit split_chosen_day(const DailyProgressPoint& pt) noexcept {
    ChosenSplit s{pt.work_seconds, pt.hobby_seconds, pt.fun_seconds};
    if (pt.focus_seconds > s.total()) s.work += pt.focus_seconds - s.total();
    return s;
}

std::wstring count_label(int64_t n, const wchar_t* one, const wchar_t* many) {
    return std::to_wstring(n) + (n == 1 ? one : many);
}

std::wstring intentional_label(const ProgressSummary& ps) {
    return (ps.intentional_pct >= 0) ? (std::to_wstring(ps.intentional_pct) + L"%") : L"—";
}

struct ProgressInsight {
    std::wstring label;
    std::wstring value;
    D2D1_COLOR_F col;
};

// Rhythm & Highlights: only the facts this range actually has, so an empty range shows no card.
std::vector<ProgressInsight> progress_insights(const ProgressSummary& ps) {
    std::vector<ProgressInsight> out;
    if (ps.tiny_breakthroughs > 0) {
        out.push_back({
            L"5-minute breakthroughs",
            count_label(ps.tiny_breakthroughs, L" start", L" starts") +
                L" (" + format_duration_hm(ps.tiny_breakthrough_seconds) + L")",
            kAccentMint
        });
    }
    if (ps.quota_tracked_days > 0) {
        out.push_back({
            L"Within service limits",
            std::to_wstring(ps.quota_within_days) + L" of " + count_label(ps.quota_tracked_days, L" day", L" days"),
            (ps.quota_within_days == ps.quota_tracked_days) ? kAccentMint : kAccentCyan
        });
    }
    if (!ps.best_focus_window.empty()) {
        out.push_back({
            L"Peak focus window",
            PlatformWin::to_wide(ps.best_focus_window) + L"  " + std::to_wstring(ps.best_focus_window_pct) + L"%",
            kAccentCyan
        });
    }
    if (ps.habits_done > 0 || ps.shelf_advances > 0 || ps.off_duty_evenings > 0) {
        const std::wstring lbl = ps.top_habit_anchor.empty()
            ? std::wstring(L"Habits & guilt-free rest")
            : (L"Habits & rest (" + PlatformWin::to_wide(ps.top_habit_anchor) + L")");
        std::wstring mtxt;
        auto append = [&mtxt](const std::wstring& part) {
            if (!mtxt.empty()) mtxt += L"   ";
            mtxt += part;
        };
        if (ps.habits_done > 0) append(count_label(ps.habits_done, L" habit", L" habits"));
        if (ps.shelf_advances > 0) append(count_label(ps.shelf_advances, L" shelf step", L" shelf steps"));
        if (ps.off_duty_evenings > 0) append(std::to_wstring(ps.off_duty_evenings) + L" Off-Duty");
        out.push_back({lbl, mtxt, kTextPrimary});
    }
    return out;
}

} // namespace

// Progress: non-punitive consistency, chosen momentum, highlights
float AppWindow::draw_stats_progress(D2D1_RECT_F view, float y) {
    y = draw_progress_kpis(view, y);
    y = draw_momentum_card(view, y);
    y = draw_balance_card(view, y);
    y = draw_highlights_card(view, y);
    return draw_recent_sessions_card(view, y);
}

float AppWindow::draw_progress_kpis(D2D1_RECT_F view, float y) {
    const auto& ps = progress_summary_;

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

    std::wstring sess_sub;
    D2D1_COLOR_F sess_sub_col = kTextMuted;
    if (ps.tiny_breakthroughs > 0) {
        sess_sub = std::to_wstring(ps.tiny_breakthroughs) + L" from 5 min";
        sess_sub_col = kAccentMint;
    } else if (ps.partial_sessions > 0) {
        sess_sub = L"+" + std::to_wstring(ps.partial_sessions) + L" partial";
    }

    const KpiCard kpis[4] = {
        {
            L"Consistency", cons_val, ps.goal_met ? kAccentMint : kTextPrimary, cons_sub, cons_sub_col,
            static_cast<float>(ps.consistency_pct) / 100.0f,
            (ps.consistency_target_pct > 0) ? (static_cast<float>(ps.consistency_target_pct) / 100.0f) : -1.0f,
            ps.goal_met ? kAccentMint : kAccentCyan
        },
        {
            L"Focus time", format_duration_hm(ps.focus_seconds), kAccentCyan,
            (ps.partial_sessions > 0 && ps.tiny_breakthroughs > 0)
                ? (L"+" + std::to_wstring(ps.partial_sessions) + L" partial")
                : L"",
            kTextMuted
        },
        {L"Sessions", std::to_wstring(ps.completed_blocks), kAccentMint, sess_sub, sess_sub_col},
        {
            L"Intentional time", intentional_label(ps), (ps.intentional_pct >= 80) ? kAccentMint : kTextPrimary, L"", kTextMuted,
            (ps.intentional_pct >= 0) ? (static_cast<float>(ps.intentional_pct) / 100.0f) : -1.0f,
            -1.0f, kAccentMint
        }
    };
    return draw_kpi_grid(view, y, kpis, 680.0f);
}

// Rolling consistency strip above a 14-day stacked chart of chosen time (Work + Hobby + Fun)
float AppWindow::draw_momentum_card(D2D1_RECT_F view, float y) {
    progress_bar_rects_.clear();
    consistency_tile_rects_.clear();
    const D2D1_RECT_F mc = D2D1::RectF(view.left, y, view.right, y + 248.0f);
    draw_glass_card(mc);
    const float l = mc.left + kCardPadding, r = mc.right - kCardPadding;
    draw_text(L"Chosen Momentum", card_title_band(mc, l, mc.left + 210.0f), fmt_h2_.Get(), kTextSecondary);

    bool readout_hi = false;
    const std::wstring readout = momentum_readout(readout_hi);
    draw_text(readout, card_title_band(mc, mc.left + 214.0f, r),
              fmt_small_right_.Get(), readout_hi ? kAccentCyan : kTextMuted);

    draw_consistency_strip(D2D1::RectF(l, mc.top + kCardHeaderH, r, mc.top + kCardHeaderH + 28.0f));
    draw_momentum_chart(D2D1::RectF(l, mc.top + kCardHeaderH + 28.0f + kLargeSpacing, r, mc.bottom - 40.0f),
                        mc.bottom - 36.0f, mc.bottom - 14.0f);
    return mc.bottom + kSectionSpacing;
}

// Header readout: the hovered tile, else the hovered bar, else a calm summary of the window.
std::wstring AppWindow::momentum_readout(bool& highlighted) const {
    const auto& ps = progress_summary_;
    highlighted = true;
    if (hovered_consistency_tile_ >= 0 && hovered_consistency_tile_ < static_cast<int>(ps.rolling_days.size())) {
        const auto& pt = ps.rolling_days[static_cast<size_t>(hovered_consistency_tile_)];
        const int64_t chosen_s = std::max(pt.focus_seconds, pt.work_seconds + pt.hobby_seconds + pt.fun_seconds);
        const std::wstring state_lbl = pt.qualified ? L"Active" : (pt.light_day ? L"Light day" : L"Rest day");
        std::wstring out = to_wide(pt.short_label) + L"   " + state_lbl;
        if (chosen_s > 0) out += L"   " + format_duration_hm(chosen_s);
        if (pt.completed_blocks > 0) out += L"   " + count_label(pt.completed_blocks, L" block", L" blocks");
        return out;
    }
    if (hovered_progress_bar_ >= 0 && hovered_progress_bar_ < static_cast<int>(ps.daily_14d.size())) {
        const auto& pt = ps.daily_14d[static_cast<size_t>(hovered_progress_bar_)];
        const int64_t total_s = std::max(pt.focus_seconds, pt.work_seconds + pt.hobby_seconds + pt.fun_seconds);
        std::wstring out = to_wide(pt.short_label) + L"   " + format_duration_hm(total_s);
        if (pt.hobby_seconds >= 60) out += L"   Hobby " + format_duration_hm(pt.hobby_seconds);
        if (pt.fun_seconds >= 60) out += L"   Fun " + format_duration_hm(pt.fun_seconds);
        if (pt.completed_blocks > 0) out += L"   " + count_label(pt.completed_blocks, L" block", L" blocks");
        return out;
    }
    highlighted = false;
    std::wstring out = L"Last " + std::to_wstring(ps.consistency_window_days) + L" days: " +
                       std::to_wstring(ps.qualified_days) + L" active";
    if (ps.light_days > 0) out += L"   " + std::to_wstring(ps.light_days) + L" light";
    return out;
}

// Non-punitive: rest days are calm neutral wells, never red.
void AppWindow::draw_consistency_strip(D2D1_RECT_F strip) {
    const auto& ps = progress_summary_;
    draw_glass_well(strip, false, 8.0f);
    const size_t n_roll = ps.rolling_days.size();
    if (n_roll == 0) return;

    const float spad = 8.0f;
    const float sgap = (n_roll > 24) ? 3.0f : 4.0f;
    const float avail_sw = (strip.right - strip.left) - spad * 2.0f;
    const float tile_w = std::max(6.0f, (avail_sw - sgap * static_cast<float>(n_roll - 1)) / static_cast<float>(n_roll));
    consistency_tile_rects_.resize(n_roll);
    for (size_t i = 0; i < n_roll; ++i) {
        const auto& pt = ps.rolling_days[i];
        const float tx = strip.left + spad + static_cast<float>(i) * (tile_w + sgap);
        const D2D1_RECT_F tr = D2D1::RectF(tx, strip.top + 7.0f, tx + tile_w, strip.bottom - 7.0f);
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

// label_top/label_bottom: the band below the chart for the sparse x-axis labels.
void AppWindow::draw_momentum_chart(D2D1_RECT_F chart, float label_top, float label_bottom) {
    const auto& ps = progress_summary_;
    draw_glass_well(chart, false, 10.0f);

    int64_t max_day_s = 1800; // 30m minimum visual scale so small wins look truthful & proportionate
    bool any_bar = false;
    for (const auto& pt : ps.daily_14d) {
        const int64_t v = split_chosen_day(pt).total();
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
            const ChosenSplit day = split_chosen_day(pt);
            const int64_t val = day.total();
            const float ratio = static_cast<float>(val) / static_cast<float>(max_day_s);
            const float total_bh = (val > 0) ? std::max(8.0f, max_h * std::clamp(ratio, 0.0f, 1.0f)) : 4.0f;
            const bool is_today = (i + 1 == n_days);
            const bool hov = (hovered_progress_bar_ == static_cast<int>(i));

            progress_bar_rects_[i] = clip_hit_rect(D2D1::RectF(bx - 2.0f, chart.top, bx + bar_w + 2.0f, chart.bottom));

            const D2D1_RECT_F full_bar = D2D1::RectF(bx, base_y - total_bh, bx + bar_w, base_y);
            if (val > 0) {
                draw_bar_segments(full_bar, total_bh, {day.work, day.hobby, day.fun});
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
                          D2D1::RectF(bx - 16.0f, label_top, bx + bar_w + 16.0f, label_bottom),
                          fmt_small_center_.Get(), is_today ? kAccentCyan : kTextMuted);
            }
        }
    }
    if (!any_bar) {
        draw_text(L"Start a focus block, hobby session, or activity to build momentum.",
                  chart, fmt_small_center_.Get(), kTextMuted);
    }
}

// Work, Hobby, Fun stacked bottom-up with 2px gaps; the top segment takes the rounding remainder.
void AppWindow::draw_bar_segments(D2D1_RECT_F full_bar, float total_h, const std::array<int64_t, 3>& seg_v) {
    const D2D1_COLOR_F seg_c[3] = {kAccentSapphire, kAccentCyan, kAccentMint};
    const int64_t val = seg_v[0] + seg_v[1] + seg_v[2];
    int seg_cnt = 0;
    for (int64_t v : seg_v) if (v > 0) ++seg_cnt;
    const float seg_gap = (seg_cnt > 1) ? 2.0f : 0.0f;
    const float usable_h = std::max(4.0f, total_h - seg_gap * static_cast<float>(seg_cnt - 1));
    float cur_bot = full_bar.bottom;
    int drawn = 0;
    for (size_t s = 0; s < 3; ++s) {
        if (seg_v[s] <= 0) continue;
        const bool is_last = (drawn + 1 == seg_cnt);
        const float sh = is_last
            ? std::max(3.0f, cur_bot - full_bar.top)
            : std::max(3.0f, usable_h * (static_cast<float>(seg_v[s]) / static_cast<float>(val)));
        const float seg_top = std::max(full_bar.top, cur_bot - sh);
        brush_->SetColor(seg_c[s]);
        dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(full_bar.left, seg_top, full_bar.right, cur_bot), 3.0f, 3.0f), brush_.Get());
        cur_bot = seg_top - seg_gap;
        ++drawn;
    }
}

// Chosen Life Balance: Work · Hobby · Fun vs mindless drift, plus the drift delta
float AppWindow::draw_balance_card(D2D1_RECT_F view, float y) {
    const auto& ps = progress_summary_;
    const D2D1_RECT_F bc = D2D1::RectF(view.left, y, view.right, y + 114.0f);
    draw_glass_card(bc);
    const float l = bc.left + kCardPadding, r = bc.right - kCardPadding;
    draw_text(L"Chosen Life Balance", card_title_band(bc, l, bc.left + 200.0f), fmt_h2_.Get(), kTextSecondary);
    const int64_t bal_total = ps.work_seconds + ps.hobby_seconds + ps.fun_seconds + ps.drift_seconds;
    if (ps.prior_drift_seconds >= 0 && ps.drift_seconds + 60 <= ps.prior_drift_seconds) {
        const int64_t saved = ps.prior_drift_seconds - ps.drift_seconds;
        draw_text(L"Drift down " + format_duration_hm(saved),
                  card_title_band(bc, bc.right - 220.0f, r),
                  fmt_mono_right_.Get(), kAccentMint);
    } else if (bal_total > 0) {
        draw_text(L"Intentional " + intentional_label(ps), card_title_band(bc, bc.right - 160.0f, r),
                  fmt_mono_right_.Get(), kAccentMint);
    }

    const D2D1_RECT_F bbar = D2D1::RectF(l, bc.top + kCardHeaderH, r, bc.top + kCardHeaderH + 18.0f);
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

    const float leg_w = (r - l) / 4.0f;
    for (int i = 0; i < 4; ++i) {
        const float lx = l + static_cast<float>(i) * leg_w;
        const float ly = bbar.bottom + kLargeSpacing;
        brush_->SetColor(bcols[i]);
        dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(lx, ly + 4.0f, lx + 10.0f, ly + 14.0f), 3.0f, 3.0f), brush_.Get());
        draw_text(std::wstring(blbls[i]) + L"  " + format_duration_hm(bvals[i]),
                  D2D1::RectF(lx + 15.0f, ly, lx + leg_w - 4.0f, ly + 18.0f), fmt_small_.Get(), kTextSecondary);
    }
    return bc.bottom + kSectionSpacing;
}

// Shown only when real insights exist: zero clutter when empty.
float AppWindow::draw_highlights_card(D2D1_RECT_F view, float y) {
    const std::vector<ProgressInsight> insights = progress_insights(progress_summary_);
    if (insights.empty()) return y;

    const bool two_col_ins = ((view.right - view.left) >= 580.0f && insights.size() > 1);
    const size_t rows = two_col_ins ? ((insights.size() + 1) / 2) : insights.size();
    const float ih = list_card_height(rows, kRowTallH);
    const D2D1_RECT_F ic = D2D1::RectF(view.left, y, view.right, y + ih);
    draw_glass_card(ic);
    const float l = ic.left + kCardPadding, rr = ic.right - kCardPadding;
    draw_text(L"Rhythm & Highlights", card_title_band(ic, l, rr), fmt_h2_.Get(), kTextSecondary);

    const float cell_w = two_col_ins ? std::floor((rr - l - kRowGap) * 0.5f) : (rr - l);
    for (size_t i = 0; i < insights.size(); ++i) {
        const size_t r = two_col_ins ? (i / 2) : i;
        const size_t c = two_col_ins ? (i % 2) : 0;
        const float ix = (c == 0) ? l : (rr - cell_w);
        const float iy = ic.top + kCardHeaderH + static_cast<float>(r) * (kRowTallH + kRowGap);
        const D2D1_RECT_F cell = D2D1::RectF(ix, iy, ix + cell_w, iy + kRowTallH);
        draw_glass_well(cell, false, kCornerRadius);
        draw_text(insights[i].label, D2D1::RectF(cell.left + kRowPadX, cell.top + 7.0f, cell.right - kRowPadX, cell.top + 25.0f),
                  fmt_small_.Get(), kTextMuted);
        draw_text(insights[i].value, D2D1::RectF(cell.left + kRowPadX, cell.top + 25.0f, cell.right - kRowPadX, cell.bottom - 6.0f),
                  fmt_body_.Get(), insights[i].col);
    }
    return ic.bottom + kSectionSpacing;
}

// Completed sessions plus partial focus credit, newest first
float AppWindow::draw_recent_sessions_card(D2D1_RECT_F view, float y) {
    const auto& ps = progress_summary_;
    const size_t win_n = std::min<size_t>(6, ps.recent_wins.size());
    const float wh = (win_n == 0) ? 156.0f : list_card_height(win_n, kRowH);
    const D2D1_RECT_F wc = D2D1::RectF(view.left, y, view.right, y + wh);
    draw_glass_card(wc);
    draw_text(L"Recent Sessions", card_title_band(wc, wc.left + kCardPadding, wc.right - kCardPadding), fmt_h2_.Get(), kTextSecondary);

    if (win_n == 0) {
        draw_placeholder_message(
            D2D1::RectF(wc.left, wc.top + 40.0f, wc.right, wc.bottom - 8.0f),
            L"No focus sessions yet",
            L"Start a 5-minute or 25-minute block to build steady consistency.",
            L"Go to Today", "pr_go_td", [this]() { switch_page(NavPage::Today); });
        return wc.bottom + 8.0f;
    }

    float wy = wc.top + kCardHeaderH;
    for (size_t i = 0; i < win_n; ++i) {
        const auto& win = ps.recent_wins[i];
        const D2D1_RECT_F row = D2D1::RectF(wc.left + kCardPadding, wy, wc.right - kCardPadding, wy + kRowH);
        if (i % 2 == 1) {
            brush_->SetColor(kRowAltBg);
            dc_->FillRoundedRectangle(D2D1::RoundedRect(row, kCornerRadius, kCornerRadius), brush_.Get());
        } else {
            draw_glass_well(row, false, kCornerRadius);
        }
        const D2D1_COLOR_F bcol = (win.bucket == LifeBucket::Hobby) ? kAccentCyan
            : (win.bucket == LifeBucket::Fun ? kAccentMint : kAccentSapphire);
        // Leading bucket pill, title, then trailing state pill and duration
        const D2D1_RECT_F bucket_pill = centered_in_row(row, row.left + kRowPadX + 58.0f, 58.0f, kPillH);
        const D2D1_RECT_F dur_r = D2D1::RectF(row.right - kRowPadX - 58.0f, row.top, row.right - kRowPadX, row.bottom);
        const D2D1_RECT_F state_pill = centered_in_row(row, dur_r.left - kRowBtnGap, 54.0f, kPillH);
        draw_pill(bucket_pill, to_wide(bucket_label(win.bucket)), D2D1_COLOR_F{bcol.r, bcol.g, bcol.b, 0.16f}, bcol);
        draw_text(to_wide(win.title), D2D1::RectF(bucket_pill.right + kLargeSpacing, row.top, state_pill.left - kLargeSpacing, row.bottom),
                  fmt_body_.Get(), kTextPrimary);
        if (win.extended_from_tiny) {
            draw_pill(state_pill, L"5 min+", rgba(110, 240, 207, 0.18f), kAccentMint);
        } else if (win.tiny_mode) {
            draw_pill(state_pill, L"5 min", rgba(110, 240, 207, 0.15f), kAccentMint);
        } else if (!win.completed) {
            draw_pill(state_pill, L"Partial", rgba(154, 184, 218, 0.14f), kTextSecondary);
        }
        draw_text(format_duration_hm(win.duration_sec), dur_r, fmt_mono_right_.Get(), kTextSecondary);
        wy += kRowH + kRowGap;
    }
    return wc.bottom + 8.0f;
}

// Activity: ActivityWatch replacement + manual category rules
float AppWindow::draw_stats_activity(D2D1_RECT_F view, float y) {
    const float w = view.right - view.left;
    const bool has_filter = !in_activity_filter_.empty();
    constexpr float kFilterH = 34.0f;
    draw_text_input(D2D1::RectF(view.left, y, has_filter ? (view.right - kFilterH - kMediumSpacing) : view.right, y + kFilterH),
                    TextFieldId::ActivityFilter, in_activity_filter_, L"Filter apps, websites, or categories");
    if (has_filter) {
        draw_button(D2D1::RectF(view.right - kFilterH, y, view.right, y + kFilterH), L"×", "af_clr", 0, [this]() {
            in_activity_filter_.clear();
            refresh_activity_summary();
        });
    }
    y += kFilterH + kSectionSpacing;

    const KpiCard kpis[4] = {
        {L"Active time",    format_duration_hm(activity_summary_.active_seconds), kTextPrimary},
        {L"Work & focus",   format_duration_hm(activity_summary_.work_seconds),   kAccentCyan},
        {L"Mindless drift", format_duration_hm(activity_summary_.drift_seconds),  kAccentPink},
        {L"Away",           format_duration_hm(activity_summary_.afk_seconds),    kTextSecondary}
    };
    y = draw_kpi_grid(view, y, kpis, 560.0f);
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
    D2D1_RECT_F tlc = D2D1::RectF(view.left, y, view.right, y + 126.0f);
    draw_glass_card(tlc);
    const float tl_l = tlc.left + kCardPadding, tl_r = tlc.right - kCardPadding;
    draw_text(L"Activity Timeline", card_title_band(tlc, tl_l, tlc.left + 180.0f), fmt_h2_.Get(), kTextSecondary);

    std::wstring tl_info;
    if (hovered_timeline_idx_ >= 0 && hovered_timeline_idx_ < static_cast<int>(activity_summary_.timeline.size())) {
        const auto& ev = activity_summary_.timeline[static_cast<size_t>(hovered_timeline_idx_)];
        const std::string name = !ev.domain.empty() ? ev.domain : ev.app_exe;
        tl_info = to_wide(name + "  " + ev.category + "  ") + format_duration_hm(ev.end_epoch_s - ev.start_epoch_s);
    } else {
        const bool ext_ok = activity_watcher_.browser_extension_seen_recently(now_epoch());
        tl_info = ext_ok ? L"Browser extension active" : L"Window and title tracking";
    }
    draw_text(tl_info, card_title_band(tlc, tlc.left + 184.0f, tl_r),
              fmt_small_right_.Get(), hovered_timeline_idx_ >= 0 ? kAccentCyan : kTextMuted);

    D2D1_RECT_F bar_well = D2D1::RectF(tl_l, tlc.top + kCardHeaderH, tl_r, tlc.top + kCardHeaderH + 30.0f);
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
    float lx = tl_l;
    const float ly = bar_well.bottom + kLargeSpacing;
    for (const auto& [lbl, col] : legend) {
        brush_->SetColor(col);
        dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(lx, ly + 4.0f, lx + 10.0f, ly + 14.0f), 3.0f, 3.0f), brush_.Get());
        draw_text(lbl, D2D1::RectF(lx + 15.0f, ly, lx + 68.0f, ly + 18.0f), fmt_small_.Get(), kTextMuted);
        lx += 66.0f;
    }
    y = tlc.bottom + kSectionSpacing;

    // Category Breakdown Card
    if (!activity_summary_.categories.empty()) {
        const size_t cat_n = std::min<size_t>(6, activity_summary_.categories.size());
        constexpr float kCatRowH = 22.0f, kCatStep = 28.0f;
        D2D1_RECT_F cc = D2D1::RectF(view.left, y, view.right,
                                     y + kCardHeaderH + static_cast<float>(cat_n) * kCatStep - (kCatStep - kCatRowH) + kCardPadding - 4.0f);
        draw_glass_card(cc);
        const float cl = cc.left + kCardPadding, cr = cc.right - kCardPadding;
        draw_text(L"Categories", card_title_band(cc, cl, cr), fmt_h2_.Get(), kTextSecondary);
        const double total_act = std::max<double>(1.0, static_cast<double>(activity_summary_.active_seconds));
        float cy = cc.top + kCardHeaderH - 4.0f;
        for (size_t i = 0; i < cat_n; ++i) {
            const auto& c = activity_summary_.categories[i];
            const float pct = static_cast<float>(static_cast<double>(c.seconds) / total_act);
            draw_text(to_wide(c.category), D2D1::RectF(cl, cy, cl + 130.0f, cy + kCatRowH), fmt_small_.Get(), kTextPrimary);
            D2D1_RECT_F track = D2D1::RectF(cl + 136.0f, cy + 6.0f, cr - 102.0f, cy + 16.0f);
            brush_->SetColor(rgba(255, 255, 255, 0.06f));
            dc_->FillRoundedRectangle(D2D1::RoundedRect(track, 5.0f, 5.0f), brush_.Get());
            const float fw = std::max(4.0f, (track.right - track.left) * std::clamp(pct, 0.0f, 1.0f));
            brush_->SetColor(cat_color(c.category, c.bucket, false));
            dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(track.left, track.top, track.left + fw, track.bottom), 5.0f, 5.0f), brush_.Get());
            wchar_t pb[40]{};
            std::swprintf(pb, 40, L"%s (%d%%)", format_duration_hm(c.seconds).c_str(), static_cast<int>(std::round(pct * 100.0f)));
            draw_text(pb, D2D1::RectF(cr - 96.0f, cy, cr, cy + kCatRowH), fmt_mono_right_.Get(), kTextSecondary);
            cy += kCatStep;
        }
        y = cc.bottom + kSectionSpacing;
    }

    // Top Apps & Top Websites with 1-click clickable Category Pills!
    auto draw_ranked_card = [&](D2D1_RECT_F card, const wchar_t* title, const std::vector<ActivityItemTotal>& items,
                                const char* match_field, const char* id_prefix,
                                const wchar_t* empty_title, const wchar_t* empty_desc) {
        draw_glass_card(card);
        const float pl = card.left + kCardPadding, pr = card.right - kCardPadding;
        draw_text(title, card_title_band(card, pl, card.left + 144.0f), fmt_h2_.Get(), kTextSecondary);
        if (!items.empty()) {
            draw_text(L"Click category to edit", card_title_band(card, card.left + 148.0f, pr), fmt_small_right_.Get(), kTextMuted);
        }
        if (items.empty()) {
            draw_placeholder_message(D2D1::RectF(card.left, card.top + 40.0f, card.right, card.bottom - 8.0f),
                                     empty_title, empty_desc, L"", nullptr, nullptr);
            return;
        }
        const int64_t max_s = std::max<int64_t>(1, items.front().seconds);
        float ry = card.top + kCardHeaderH;
        const size_t n = std::min<size_t>(8, items.size());
        for (size_t i = 0; i < n; ++i) {
            const auto& it = items[i];
            const float cat_w = std::clamp(static_cast<float>(it.category.size()) * 6.5f + 16.0f, 56.0f, 106.0f);
            const float dur_w = 56.0f;
            const float cat_r = pr - dur_w - kRowBtnGap;
            const float cat_l = cat_r - cat_w;

            draw_text(to_wide(it.label), D2D1::RectF(pl, ry, cat_l - 8.0f, ry + 20.0f), fmt_small_.Get(), kTextPrimary);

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

            draw_text(format_duration_hm(it.seconds), D2D1::RectF(pr - dur_w, ry, pr, ry + 20.0f), fmt_mono_right_.Get(), kTextSecondary);
            D2D1_RECT_F tr = D2D1::RectF(pl, ry + 24.0f, pr, ry + 30.0f);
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
    // Ranked rows are 30 tall (label + bar) on a 36 step
    auto ranked_h = [](size_t rows) { return kCardHeaderH + static_cast<float>(rows) * 36.0f - 6.0f + kCardPadding; };
    const float rank_h = max_rows == 0 ? 156.0f : ranked_h(max_rows);
    if (w >= 620.0f) {
        const float cw = std::floor((w - kSectionSpacing) * 0.5f);
        draw_ranked_card(D2D1::RectF(view.left, y, view.left + cw, y + rank_h),
                         L"Top Apps", activity_summary_.top_apps, "exe", "cat_a_",
                         L"No app activity yet", L"Switch between windows to record active time.");
        draw_ranked_card(D2D1::RectF(view.left + cw + kSectionSpacing, y, view.right, y + rank_h),
                         L"Top Websites", activity_summary_.top_domains, "domain", "cat_d_",
                         L"No website activity yet", L"Browser sites appear here automatically.");
        return y + rank_h + 8.0f;
    } else {
        const float ah = activity_summary_.top_apps.empty() ? 156.0f : ranked_h(std::min<size_t>(8, activity_summary_.top_apps.size()));
        draw_ranked_card(D2D1::RectF(view.left, y, view.right, y + ah),
                         L"Top Apps", activity_summary_.top_apps, "exe", "cat_a_",
                         L"No app activity yet", L"Switch between windows to record active time.");
        y += ah + kSectionSpacing;
        const float dh = activity_summary_.top_domains.empty() ? 156.0f : ranked_h(std::min<size_t>(8, activity_summary_.top_domains.size()));
        draw_ranked_card(D2D1::RectF(view.left, y, view.right, y + dh),
                         L"Top Websites", activity_summary_.top_domains, "domain", "cat_d_",
                         L"No website activity yet", L"Browser sites appear here automatically.");
        return y + dh + 8.0f;
    }
}

// Input: keyboard & mouse thermal heatmaps
float AppWindow::draw_stats_input(D2D1_RECT_F view, float y) {
    const float w = view.right - view.left;
    const KpiCard cards[4] = {
        {L"Mouse travel today", format_meters(telemetry_.mouse_meters_today), kTextPrimary},
        {L"Keystrokes today",   format_count(telemetry_.keystrokes_today),    kTextPrimary},
        {L"Clicks today",       format_count(telemetry_.clicks_today),        kTextPrimary},
        {L"Completed blocks",   std::to_wstring(telemetry_.shipped_blocks_total), kAccentMint}
    };
    y = draw_kpi_grid(view, y, cards, 560.0f);
    D2D1_RECT_F hm = D2D1::RectF(view.left, y, view.right, y + 324.0f);
    draw_glass_card(hm);
    const float hm_l = hm.left + kCardPadding, hm_r = hm.right - kCardPadding;
    // Tabs sit centered on the card title band
    const D2D1_RECT_F tab_band = card_title_band(hm, hm_l, hm_r);
    const float tab_top = std::floor((tab_band.top + tab_band.bottom - 28.0f) * 0.5f);
    draw_segmented(D2D1::RectF(hm_l, tab_top, hm_l + 310.0f, tab_top + 28.0f),
                   {L"Keyboard", L"Mouse Move", L"Mouse Clicks"}, stats_tab_, "s_tab",
                   [this](int i) { stats_tab_ = i; }, 8.0f, {88.0f, 102.0f, 104.0f});

    if (w >= 560.0f) {
        std::wstring right_lbl;
        if (stats_tab_ == 0 && hovered_key_idx_ >= 0 && hovered_key_idx_ < 30) {
            const uint32_t cnt = telemetry_.key_heat[static_cast<size_t>(hovered_key_idx_)];
            right_lbl = std::wstring(L"Key ") + kKeyLabels[hovered_key_idx_] + L": " +
                        std::to_wstring(cnt) + (cnt == 1 ? L" press" : L" presses");
        } else {
            right_lbl = L"All-time   " + format_meters(telemetry_.mouse_meters_total) + L"   " + format_count(telemetry_.keystrokes_total) + L" keys";
        }
        draw_text(right_lbl, card_title_band(hm, hm_l + 318.0f, hm_r),
                  fmt_mono_right_.Get(), (stats_tab_ == 0 && hovered_key_idx_ >= 0) ? kAccentCyan : kTextMuted);
    }

    D2D1_RECT_F well = D2D1::RectF(hm_l, hm.top + kCardHeaderH + 4.0f, hm_r, hm.bottom - kCardPadding);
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
    draw_text(L"Guard & Quotas", D2D1::RectF(view.left, y, view.right - 130.0f, y + kPageHeaderH), fmt_h1_.Get(), kTextPrimary);
    draw_button(header_button(view.right, y, 118.0f), L"Add Limit…", "gq_add", 1, [this]() { open_modal(ModalKind::NewQuota); });
    y = below_page_header(y);

    const int64_t now_s = now_epoch();
    if (utility_unlock_until_epoch_ > now_s) {
        const int rem_m = std::max(1, static_cast<int>((utility_unlock_until_epoch_ - now_s + 59) / 60));
        draw_inline_message(
            D2D1::RectF(view.left, y, view.right, y + 36.0f),
            L"Utility access unlocked (" + std::to_wstring(rem_m) + L" min remaining)", 3);
        y += 36.0f + kSectionSpacing;
    }

    D2D1_RECT_F fgc = D2D1::RectF(view.left, y, view.right, y + 72.0f);
    draw_glass_card(fgc);
    const float fl = fgc.left + kCardPadding, fr = fgc.right - kCardPadding;
    draw_text(L"Active Window", D2D1::RectF(fl, fgc.top + 14.0f, fgc.right - 220.0f, fgc.top + 32.0f), fmt_small_.Get(), kAccentCyan);
    const std::string right_meta = !live_snap_.domain.empty()
        ? (live_snap_.domain + "   " + live_fg_.exe_name)
        : live_fg_.exe_name;
    if (!right_meta.empty()) {
        draw_text(to_wide(right_meta), D2D1::RectF(fgc.right - 240.0f, fgc.top + 14.0f, fr, fgc.top + 32.0f), fmt_mono_right_.Get(), kTextMuted);
    }
    const std::wstring fg_txt = to_wide(
        live_fg_.window_title.empty()
            ? (live_fg_.exe_name.empty() ? "Windows" : live_fg_.exe_name)
            : live_fg_.window_title);
    draw_text(fg_txt, D2D1::RectF(fl, fgc.top + 34.0f, fr, fgc.bottom - 14.0f), fmt_body_.Get(), kTextPrimary);
    y = fgc.bottom + kSectionSpacing;

    constexpr float kQuotaRowH = 54.0f;
    const float qh = services_.empty() ? 156.0f : list_card_height(services_.size(), kQuotaRowH);
    D2D1_RECT_F qc = D2D1::RectF(view.left, y, view.right, y + qh);
    draw_glass_card(qc);
    draw_text(L"Daily Service Quotas", card_title_band(qc, qc.left + kCardPadding, qc.right - 130.0f), fmt_h2_.Get(), kTextSecondary);
    draw_text(L"Resets at 04:00", card_title_band(qc, qc.right - 130.0f, qc.right - kCardPadding), fmt_small_right_.Get(), kTextMuted);

    const std::string day_b = sched_.day_bucket(now_s);
    if (services_.empty()) {
        draw_placeholder_message(
            D2D1::RectF(qc.left, qc.top + 40.0f, qc.right, qc.bottom - 8.0f),
            L"No service limits configured",
            L"Set a daily minute quota for distracting sites or apps.",
            L"Add Limit…", "gq_emp_add", [this]() { open_modal(ModalKind::NewQuota); });
    } else {
        float qy = qc.top + kCardHeaderH;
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
            D2D1_RECT_F r = D2D1::RectF(qc.left + kCardPadding, qy, qc.right - kCardPadding, qy + kQuotaRowH);
            if (over) {
                draw_glass_well(r, true, kCornerRadius);
            } else if (row_idx % 2 == 1) {
                brush_->SetColor(kRowAltBg);
                dc_->FillRoundedRectangle(D2D1::RoundedRect(r, kCornerRadius, kCornerRadius), brush_.Get());
            } else {
                draw_glass_well(r, false, kCornerRadius);
            }

            // Trailing controls, right to left: [×][Edit] then the usage readout
            const D2D1_RECT_F del_r = centered_in_row(r, r.right - kRowPadX, kRowButtonH, kRowButtonH);
            const D2D1_RECT_F edit_r = centered_in_row(r, del_r.left - kRowBtnGap, 48.0f, kRowButtonH);
            const float usage_r = edit_r.left - kRowBtnGap;
            const float right_res = (r.right - usage_r) + 100.0f;
            draw_text(to_wide(g.name), D2D1::RectF(r.left + kRowPadX, r.top + 6.0f, r.right - right_res, r.top + 24.0f), fmt_body_.Get(), kTextPrimary);
            draw_text(to_wide(g.links_summary), D2D1::RectF(r.left + kRowPadX, r.top + 24.0f, r.right - right_res, r.top + 40.0f), fmt_small_.Get(), kTextMuted);

            // Subtle progress bar along row bottom
            D2D1_RECT_F bar = D2D1::RectF(r.left + kRowPadX, r.bottom - 8.0f, r.right - right_res - kLargeSpacing, r.bottom - 4.0f);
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
            draw_text(ub, D2D1::RectF(r.right - right_res, r.top, usage_r, r.bottom),
                      fmt_mono_right_.Get(), over ? kAccentPink : kAccentMint);

            draw_button_dyn(edit_r, L"Edit", "qe_" + g.id, 0, [this, copy = g]() {
                open_edit_quota(copy);
            });
            draw_button_dyn(del_r, L"×", "qd_" + g.id, 6, [this, copy = g]() {
                delete_with_undo(L"Service limit deleted",
                    [this, id = copy.id]() { db_.delete_service_group(id); reload_cache(); },
                    [this, copy]() { db_.upsert_service_group(copy); reload_cache(); });
            });
            qy += kQuotaRowH + kRowGap;
            ++row_idx;
        }
    }
    y = qc.bottom + kSectionSpacing;

    // Input row, then the inline result below it; 18 padding all round
    constexpr float kFieldH = 34.0f;
    const float res_h = guard_test_result_.empty() ? 0.0f : (kLargeSpacing + 36.0f);
    D2D1_RECT_F tc = D2D1::RectF(view.left, y, view.right, y + kCardHeaderH + kFieldH + res_h + kCardPadding);
    draw_glass_card(tc);
    const float tl = tc.left + kCardPadding, tr = tc.right - kCardPadding;
    draw_text(L"Test Rule Matching", card_title_band(tc, tl, tc.left + 210.0f), fmt_h2_.Get(), kTextSecondary);
    const std::wstring ai_stat = (gemini_key_available_ ? L"Local rules & Gemini" : L"Local rules & quotas") +
                                 (guard_cache_.size() > 0 ? (L"  (" + std::to_wstring(guard_cache_.size()) + L" cached)") : L"");
    draw_text(ai_stat, card_title_band(tc, tc.left + 214.0f, tr), fmt_small_right_.Get(), kTextMuted);

    const float fy = tc.top + kCardHeaderH;
    draw_text_input(D2D1::RectF(tl, fy, tr - 84.0f - kMediumSpacing, fy + kFieldH),
                    TextFieldId::GuardTestInput, in_guard_test_, L"Enter an app, domain, or window title (e.g. discord.exe or x.com)");
    draw_button(D2D1::RectF(tr - 84.0f, fy, tr, fy + kFieldH), L"Check", "gt_chk", 0, [this]() {
        run_guard_rule_tester();
    });
    if (!guard_test_result_.empty()) {
        const float ry = fy + kFieldH + kLargeSpacing;
        draw_inline_message(D2D1::RectF(tl, ry, tr, ry + 36.0f),
                            guard_test_result_, guard_test_allowed_ ? 3 : 2);
    }
    return tc.bottom + 8.0f;
}

float AppWindow::draw_page_settings(D2D1_RECT_F view, float y) {
    draw_text(L"Settings", D2D1::RectF(view.left, y, view.right - 140.0f, y + kPageHeaderH), fmt_h1_.Get(), kTextPrimary);
    if (settings_.close_to_tray) {
        draw_button(header_button(view.right, y, 128.0f), L"Hide to Tray", "st_tray", 0, [this]() { hide_to_tray(); });
    }
    y = below_page_header(y);

    // One untitled card of two-line rows, padded like every other card
    const float rh = kRowTallH;
    const float rstep = kRowTallH + kRowGap;
    D2D1_RECT_F card = D2D1::RectF(view.left, y, view.right, y + kCardPadding * 2.0f + rstep * 8.0f - kRowGap);
    draw_glass_card(card);
    const float l = card.left + kCardPadding, r = card.right - kCardPadding;
    float ry = card.top + kCardPadding;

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
        draw_glass_well(cr, false, kCornerRadius);
        draw_text(L"Mouse sensor sensitivity", D2D1::RectF(cr.left + kRowPadX, cr.top + 7.0f, cr.right - 134.0f, cr.top + 27.0f), fmt_body_.Get(), kTextPrimary);
        const std::wstring cur_cpi = std::to_wstring(static_cast<int>(std::round(settings_.mouse_cpi))) + L" DPI";
        draw_text(cur_cpi, D2D1::RectF(cr.left + kRowPadX, cr.top + 27.0f, cr.right - 134.0f, cr.bottom - 6.0f), fmt_small_.Get(), kTextMuted);
        draw_button(centered_in_row(cr, cr.right - kRowPadX, 106.0f, kRowButtonH), L"Calibrate…", "st_mcal", 0, [this]() {
            open_modal(ModalKind::CalibrateMouse);
        });
    }
    ry += rstep;
    {
        D2D1_RECT_F dr = D2D1::RectF(l, ry, r, ry + rh);
        draw_glass_well(dr, false, kCornerRadius);
        draw_text(L"Local data", D2D1::RectF(dr.left + kRowPadX, dr.top + 7.0f, dr.right - 156.0f, dr.top + 27.0f), fmt_body_.Get(), kTextPrimary);
        draw_text(L"Blocks, habits, shelves, quotas, activity, and statistics", D2D1::RectF(dr.left + kRowPadX, dr.top + 27.0f, dr.right - 156.0f, dr.bottom - 6.0f), fmt_small_.Get(), kTextMuted);
        draw_button(centered_in_row(dr, dr.right - kRowPadX, 132.0f, kRowButtonH), L"Delete All Data…", "st_clr", 6, [this]() {
            open_modal(ModalKind::ConfirmClearData);
        });
    }

    return card.bottom + 8.0f;
}

} // namespace lucent::win
