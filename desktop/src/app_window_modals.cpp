#include "app_window_internal.hpp"

#include <cstring>

namespace lucent::win {

using namespace lucent::ui::theme;
using namespace lucent::win::detail;
// ============================================================================
// DIALOGS (KDE HIG: Contrasting Outline, Field Labels, Live Validation, Right-Aligned Footer)
// ============================================================================

void AppWindow::draw_modal(float w, float h) {
    // Prevent background page fields/sliders/buttons from ever intercepting modal clicks or focus
    buttons_.clear();
    fields_.clear();
    sliders_.clear();

    const float alpha = std::clamp(modal_anim_, 0.0f, 1.0f);
    brush_->SetColor(rgba(2, 6, 14, 0.74f * alpha));
    dc_->FillRectangle(D2D1::RectF(0, 0, w, h), brush_.Get());
    buttons_.push_back(HitButton{D2D1::RectF(0, 0, w, h), hash_id("scrim", 5), [this]() { close_modal(); }, true});

    const float mw = std::min(548.0f, w - 36.0f);
    const bool compact_modal = (h < 520.0f);
    const std::wstring val_err = validate_active_modal();
    const bool show_err = !val_err.empty() &&
        (modal_submit_attempted_ ||
         (modal_ == ModalKind::NewBlock && !in_block_time_.empty() && in_block_title_.size() > 0) ||
         (modal_ == ModalKind::NewQuota && (!in_quota_name_.empty() || !in_quota_links_.empty())) ||
         (modal_ == ModalKind::EditCategoryRule && (!in_cat_pattern_.empty() || !in_cat_name_.empty())) ||
         (modal_ == ModalKind::CalibrateMouse));
    const float err_h = show_err ? 38.0f : 0.0f;

    float mh = 250.0f;
    if (modal_ == ModalKind::NewBlock) {
        const float rep_extra = comp_repeat_custom_ ? 34.0f : 0.0f;
        const float wl_extra = (comp_strict_ != Strictness::L1_Gentle) ? 54.0f : 0.0f;
        mh = (compact_modal ? 470.0f : 566.0f) + rep_extra + wl_extra + err_h + (194.0f * tune_modal_anim_);
    }
    else if (modal_ == ModalKind::NewHabit) mh = (compact_modal ? 344.0f : 386.0f) + err_h + (194.0f * tune_modal_anim_);
    else if (modal_ == ModalKind::NewShelfItem) mh = (compact_modal ? 342.0f : 382.0f) + err_h;
    else if (modal_ == ModalKind::NewQuota) mh = (compact_modal ? 336.0f : 366.0f) + err_h;
    else if (modal_ == ModalKind::ShutdownRitual) mh = 272.0f;
    else if (modal_ == ModalKind::EmergencyExit) mh = 296.0f;
    else if (modal_ == ModalKind::CalibrateMouse) mh = (compact_modal ? 336.0f : 360.0f) + err_h;
    else if (modal_ == ModalKind::ConfirmClearData) mh = 228.0f;
    else if (modal_ == ModalKind::CategoryRules) mh = std::min(460.0f, 184.0f + std::max<float>(120.0f, static_cast<float>(category_rules_.size()) * 54.0f));
    else if (modal_ == ModalKind::EditCategoryRule) mh = (compact_modal ? 356.0f : 398.0f) + err_h;
    else if (modal_ == ModalKind::ProgressGoals) mh = 342.0f;
    else if (modal_ == ModalKind::GuardAppeal) mh = (appeal_feedback_.empty() && !appeal_pending_) ? 276.0f : 318.0f;

    mh = std::min(mh, h - 28.0f);
    const float slide = (1.0f - alpha) * 14.0f;
    D2D1_RECT_F m = D2D1::RectF(std::floor((w - mw) * 0.5f), std::floor((h - mh) * 0.5f + slide),
                                std::floor((w + mw) * 0.5f), std::floor((h + mh) * 0.5f + slide));

    fill_cached_grad_rrect(m, 14.0f, grad_modal_.Get());
    brush_->SetColor(rgba(186, 224, 255, 0.34f));
    dc_->DrawRoundedRectangle(inset_rrect(m, 14.0f, 1.25f), brush_.Get(), 1.25f);
    buttons_.push_back(HitButton{m, hash_id("modal_eat", 9), []() {}, true});

    const float ml = m.left + 22.0f, mr = m.right - 22.0f;
    float cy = m.top + 18.0f;

    // Helper: crisp footer divider line above trailing action buttons
    auto draw_footer_sep = [&](float fy) {
        brush_->SetColor(kSidebarBorder);
        dc_->DrawLine(D2D1::Point2F(m.left + 1.0f, fy), D2D1::Point2F(m.right - 1.0f, fy), brush_.Get(), 1.0f);
    };

    if (modal_ == ModalKind::NewBlock || modal_ == ModalKind::NewHabit) {
        const bool is_h = (modal_ == ModalKind::NewHabit);
        const float ih = compact_modal ? 28.0f : 32.0f;
        const float bh = compact_modal ? 24.0f : 27.0f;
        const float gap = compact_modal ? 6.0f : 8.0f;
        const float lbl_h = compact_modal ? 14.0f : 15.0f;
        if (compact_modal) cy = m.top + 12.0f;

        const bool is_edit = !editing_id_.empty();
        draw_text(is_h ? (is_edit ? L"Edit Habit" : L"New Habit") : (is_edit ? L"Edit Block" : L"New Block"),
                  D2D1::RectF(ml, cy, mr - 36.0f, cy + 24.0f), fmt_h1_.Get(), kTextPrimary);
        draw_button(D2D1::RectF(mr - 28.0f, cy, mr, cy + 24.0f), L"×", "mc_x", 0, [this]() { close_modal(); });
        cy += compact_modal ? 28.0f : 34.0f;

        const float footer_top = m.bottom - (compact_modal ? 48.0f : 56.0f);
        modal_body_clip_ = D2D1::RectF(m.left + 4.0f, cy, m.right - 4.0f, footer_top - 4.0f);
        modal_viewport_h_ = std::max(60.0f, modal_body_clip_.bottom - modal_body_clip_.top);
        const bool has_mscroll = (modal_content_h_ > modal_viewport_h_ + 2.0f);
        const float br = has_mscroll ? (mr - 10.0f) : mr;

        dc_->PushAxisAlignedClip(modal_body_clip_, D2D1_ANTIALIAS_MODE_ALIASED);
        modal_clipping_hits_ = true;

        const float body_start_y = modal_body_clip_.top + 2.0f - modal_scroll_y_;
        cy = body_start_y;

        if (!is_h) {
            draw_text(L"Title", D2D1::RectF(ml, cy, br - 92.0f, cy + lbl_h), fmt_small_.Get(), kTextSecondary);
            draw_text(L"Start time", D2D1::RectF(br - 84.0f, cy, br, cy + lbl_h), fmt_small_.Get(), kTextSecondary);
            cy += lbl_h + 3.0f;
            draw_text_input(D2D1::RectF(ml, cy, br - 92.0f, cy + ih), TextFieldId::BlockTitle, in_block_title_, L"Study Physics, Ch. 4");
            draw_text_input(D2D1::RectF(br - 84.0f, cy, br, cy + ih), TextFieldId::BlockTime, in_block_time_, L"19:00");
        } else {
            draw_text(L"Habit title", D2D1::RectF(ml, cy, br, cy + lbl_h), fmt_small_.Get(), kTextSecondary);
            cy += lbl_h + 3.0f;
            draw_text_input(D2D1::RectF(ml, cy, br, cy + ih), TextFieldId::BlockTitle, in_block_title_, L"Drink water and stretch");
        }
        cy += ih + gap;

        const float bw3 = (br - ml - 12.0f) / 3.0f;
        if (!is_h) {
            draw_text(L"Category", D2D1::RectF(ml, cy, br, cy + lbl_h), fmt_small_.Get(), kTextSecondary);
            cy += lbl_h + 3.0f;
            const wchar_t* bkts[3] = {L"Work", L"Hobby", L"Fun"};
            const char* bids[3] = {"mb_0", "mb_1", "mb_2"};
            for (int i = 0; i < 3; ++i) {
                draw_button(D2D1::RectF(ml + i * (bw3 + 6.0f), cy, ml + i * (bw3 + 6.0f) + bw3, cy + bh), bkts[i], bids[i], comp_bucket_ == i ? 5 : 0, [this, i]() { comp_bucket_ = i; });
            }
            cy += bh + gap;

            draw_text(L"Strictness", D2D1::RectF(ml, cy, br - 30.0f, cy + lbl_h), fmt_small_.Get(), kTextSecondary);
            D2D1_RECT_F help_r = D2D1::RectF(br - 20.0f, cy - 2.0f, br, cy + lbl_h + 2.0f);
            strict_help_rect_ = clip_hit_rect(help_r);
            draw_button(help_r, L"?", "ms_hlp", strict_help_pinned_ ? 5 : 0, [this]() {
                strict_help_pinned_ = !strict_help_pinned_;
            });
            cy += lbl_h + 3.0f;
            const Strictness lvls[3] = {Strictness::L1_Gentle, Strictness::L2_Focused, Strictness::L3_Lockdown};
            const char* sids[3] = {"ms_0", "ms_1", "ms_2"};
            for (int i = 0; i < 3; ++i) {
                D2D1_RECT_F sr = D2D1::RectF(ml + i * (bw3 + 6.0f), cy, ml + i * (bw3 + 6.0f) + bw3, cy + bh);
                draw_button(sr, strict_word(lvls[i]), sids[i], comp_strict_ == lvls[i] ? 5 : 0, [this, s = lvls[i]]() { comp_strict_ = s; });
            }
            cy += bh + 3.0f;
            // Inline help directly below Strictness (KDE HIG: never hide important explanation exclusively in hover tooltips)
            const wchar_t* strict_summary = L"Topmost reminder and contextual app & site guard during the block.";
            if (comp_strict_ == Strictness::L1_Gentle) {
                strict_summary = L"Topmost reminder, warm pad chime, and 1-click open. No blocking.";
            } else if (comp_strict_ == Strictness::L3_Lockdown) {
                strict_summary = L"Topmost reminder, app & site guard, and anti-bypass lockdown.";
            }
            draw_text(strict_summary, D2D1::RectF(ml, cy, br, cy + 15.0f), fmt_small_.Get(), kTextMuted);
            cy += 15.0f + gap;

            draw_text(L"Duration", D2D1::RectF(ml, cy, br, cy + lbl_h), fmt_small_.Get(), kTextSecondary);
            cy += lbl_h + 3.0f;
            const int durs[4] = {15, 25, 45, 60};
            const char* dids[4] = {"md_0", "md_1", "md_2", "md_3"};
            const float bw4 = (br - ml - 18.0f) / 4.0f;
            for (int i = 0; i < 4; ++i) {
                draw_button(D2D1::RectF(ml + i * (bw4 + 6.0f), cy, ml + i * (bw4 + 6.0f) + bw4, cy + bh),
                            std::to_wstring(durs[i]) + L" min", dids[i], comp_dur_min_ == durs[i] ? 5 : 0, [this, d = durs[i]]() { comp_dur_min_ = d; });
            }
            cy += bh + gap;

            // Repeat schedule (progressive disclosure: custom weekday pills only shown when Custom is selected)
            draw_text(L"Repeat", D2D1::RectF(ml, cy, br, cy + lbl_h), fmt_small_.Get(), kTextSecondary);
            cy += lbl_h + 3.0f;
            const wchar_t* rlbls[4] = {L"Once", L"Daily", L"Weekdays", L"Custom"};
            const char* rids[4] = {"mrp_0", "mrp_1", "mrp_2", "mrp_3"};
            const int rep_sel = comp_repeat_custom_ ? 3 : (comp_repeat_mask_ == 0 ? 0 : (comp_repeat_mask_ == 0x7Fu ? 1 : (comp_repeat_mask_ == 0x3Eu ? 2 : 3)));
            for (int i = 0; i < 4; ++i) {
                draw_button(D2D1::RectF(ml + i * (bw4 + 6.0f), cy, ml + i * (bw4 + 6.0f) + bw4, cy + bh),
                            rlbls[i], rids[i], rep_sel == i ? 5 : 0, [this, i]() {
                    if (i == 0) { comp_repeat_mask_ = 0; comp_repeat_custom_ = false; }
                    else if (i == 1) { comp_repeat_mask_ = 0x7Fu; comp_repeat_custom_ = false; }
                    else if (i == 2) { comp_repeat_mask_ = 0x3Eu; comp_repeat_custom_ = false; }
                    else {
                        comp_repeat_custom_ = true;
                        if (comp_repeat_mask_ == 0) comp_repeat_mask_ = 0x3Eu;
                    }
                });
            }
            cy += bh + (comp_repeat_custom_ ? 6.0f : gap);

            if (comp_repeat_custom_) {
                static constexpr int kDayBits[7] = {1, 2, 3, 4, 5, 6, 0}; // Mon..Sun
                const wchar_t* dlbls[7] = {L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat", L"Sun"};
                const char* dids7[7] = {"mrd_0", "mrd_1", "mrd_2", "mrd_3", "mrd_4", "mrd_5", "mrd_6"};
                const float bw7 = (br - ml - 30.0f) / 7.0f;
                for (int i = 0; i < 7; ++i) {
                    const uint8_t bit = static_cast<uint8_t>(1u << kDayBits[i]);
                    const bool on = (comp_repeat_mask_ & bit) != 0;
                    draw_button(D2D1::RectF(ml + i * (bw7 + 5.0f), cy, ml + i * (bw7 + 5.0f) + bw7, cy + bh),
                                dlbls[i], dids7[i], on ? 5 : 0, [this, bit]() {
                        comp_repeat_mask_ ^= bit;
                    });
                }
                cy += bh + gap;
            }
        } else {
            draw_text(L"Trigger event", D2D1::RectF(ml, cy, br, cy + lbl_h), fmt_small_.Get(), kTextSecondary);
            cy += lbl_h + 3.0f;
            const TriggerType trs[3] = {TriggerType::PcUnlock, TriggerType::IdleReturn15m, TriggerType::AfterBlock};
            const wchar_t* tl[3] = {L"System Unlock", L"Idle 15 min", L"After Block"};
            const char* hids[3] = {"mh_0", "mh_1", "mh_2"};
            for (int i = 0; i < 3; ++i) {
                draw_button(D2D1::RectF(ml + i * (bw3 + 6.0f), cy, ml + i * (bw3 + 6.0f) + bw3, cy + bh), tl[i], hids[i], comp_habit_trigger_ == trs[i] ? 5 : 0, [this, tr = trs[i]]() { comp_habit_trigger_ = tr; });
            }
            cy += bh + gap;
        }

        draw_text(L"First 5-minute step (optional)", D2D1::RectF(ml, cy, br, cy + lbl_h), fmt_small_.Get(), kTextSecondary);
        cy += lbl_h + 3.0f;
        draw_text_input(D2D1::RectF(ml, cy, br, cy + ih), TextFieldId::BlockTiny, in_block_tiny_, L"Write Problem 1 variables");
        cy += ih + gap;

        draw_text(L"Link or file to open (optional)", D2D1::RectF(ml, cy, br, cy + lbl_h), fmt_small_.Get(), kTextSecondary);
        cy += lbl_h + 3.0f;
        draw_text_input(D2D1::RectF(ml, cy, br - 94.0f, cy + ih), TextFieldId::BlockLaunch, in_block_launch_, L"https://ocw.mit.edu or local file path");
        draw_button(D2D1::RectF(br - 86.0f, cy, br, cy + ih), L"Browse…", "mb_brw", 0, [this]() {
            const std::wstring picked = PlatformWin::browse_file_dialog(hwnd_);
            if (!picked.empty()) in_block_launch_ = picked;
        });
        cy += ih + gap;

        if (!is_h && comp_strict_ != Strictness::L1_Gentle) {
            draw_text(L"Allowed apps (optional)", D2D1::RectF(ml, cy, br, cy + lbl_h), fmt_small_.Get(), kTextSecondary);
            cy += lbl_h + 3.0f;
            draw_text_input(D2D1::RectF(ml, cy, br, cy + ih), TextFieldId::BlockAllowedApps, in_block_allowed_,
                            L"e.g. code.exe, blender.exe, wikipedia.org");
            cy += ih + gap;
        }

        // Tidy single-row Reminder sound controls so the entire form fits cleanly without orphan labels
        const float snd_h = bh + 2.0f;
        draw_text(L"Reminder sound", D2D1::RectF(ml, cy, br - 196.0f, cy + snd_h), fmt_small_.Get(), kTextSecondary);
        draw_button(D2D1::RectF(br - 188.0f, cy, br - 84.0f, cy + snd_h), L"♪ Preview", "mc_pl", 0, [this]() { play_pad_preview(comp_pad_); });
        draw_button(D2D1::RectF(br - 76.0f, cy, br, cy + snd_h), tune_open_modal_ ? L"Tune ▴" : L"Tune ▾", "mc_tn", 0, [this]() {
            tune_open_modal_ = !tune_open_modal_;
            if (tune_open_modal_) modal_scroll_target_ += 196.0f;
            animating_ = animations_enabled();
        });
        cy += snd_h + gap;

        if (show_err) {
            draw_inline_message(D2D1::RectF(ml, cy, br, cy + 32.0f), val_err, 2);
            cy += 38.0f;
        }

        const float th = 190.0f * tune_modal_anim_;
        if (th > 4.0f) {
            D2D1_RECT_F tr = D2D1::RectF(ml, cy, br, cy + th);
            D2D1_RECT_F tr_clip = D2D1::RectF(tr.left - 2.0f, tr.top - 2.0f, tr.right + 2.0f, tr.bottom + 2.0f);
            dc_->PushAxisAlignedClip(tr_clip, D2D1_ANTIALIAS_MODE_ALIASED);
            draw_tune_panel(D2D1::RectF(tr.left, tr.top, tr.right, tr.top + 188.0f), comp_pad_, true);
            dc_->PopAxisAlignedClip();
            cy += th + 8.0f;
        }

        modal_content_h_ = std::max(0.0f, (cy - body_start_y) + 8.0f);
        modal_clipping_hits_ = false;
        dc_->PopAxisAlignedClip();

        // Subtle modal vertical scrollbar when body content exceeds visible viewport
        if (modal_content_h_ > modal_viewport_h_ + 2.0f) {
            const float track_h = modal_body_clip_.bottom - modal_body_clip_.top;
            const float thumb_h = std::max(24.0f, track_h * (modal_viewport_h_ / modal_content_h_));
            const float ratio = std::clamp(modal_scroll_y_ / std::max(1.0f, modal_content_h_ - modal_viewport_h_), 0.0f, 1.0f);
            const float ty = modal_body_clip_.top + ratio * (track_h - thumb_h);
            modal_scrollbar_track_ = D2D1::RectF(m.right - 13.0f, modal_body_clip_.top, m.right - 8.0f, modal_body_clip_.bottom);
            D2D1_RECT_F thumb = D2D1::RectF(m.right - 13.0f, ty, m.right - 8.0f, ty + thumb_h);
            brush_->SetColor(dragging_modal_scrollbar_ ? rgba(180, 224, 255, 0.55f) : rgba(180, 220, 255, 0.30f));
            dc_->FillRoundedRectangle(D2D1::RoundedRect(thumb, 2.5f, 2.5f), brush_.Get());
        } else {
            modal_scrollbar_track_ = D2D1::RectF(0, 0, 0, 0);
        }

        draw_footer_sep(footer_top);
        const bool can_save = val_err.empty();
        const float f_top = compact_modal ? (m.bottom - 39.0f) : (m.bottom - 44.0f);
        const float f_bot = compact_modal ? (m.bottom - 10.0f) : (m.bottom - 14.0f);
        const std::wstring save_lbl = is_edit ? L"Save Changes" : (is_h ? L"Save Habit" : L"Save Block");
        draw_button(D2D1::RectF(mr - 220.0f, f_top, mr - 96.0f, f_bot), save_lbl, "mc_sv", 1, [this]() { submit_active_modal(); }, can_save);
        draw_button(D2D1::RectF(mr - 88.0f, f_top, mr, f_bot), L"Cancel", "mc_cn", 0, [this]() { close_modal(); });

        // Contextual Help popover for Strictness (? button — clickable & hoverable, KDE HIG ContextualHelpButton pattern)
        if (!is_h && (strict_help_pinned_ || strict_help_hovered_)) {
            const D2D1_RECT_F anchor = strict_help_rect_;
            if (anchor.right > anchor.left) {
                const int sel_idx = (comp_strict_ == Strictness::L1_Gentle) ? 0
                                  : (comp_strict_ == Strictness::L3_Lockdown ? 2 : 1);
                struct CheckItem { bool on; const wchar_t* text; };
                const CheckItem items[3][4] = {
                    {
                        {true,  L"Topmost reminder & warm pad chime"},
                        {true,  L"1-click target open & 5-minute start"},
                        {false, L"Contextual app & site guard"},
                        {false, L"Cross-device lockdown & anti-bypass"}
                    },
                    {
                        {true,  L"Topmost reminder & warm pad chime"},
                        {true,  L"1-click target open & 5-minute start"},
                        {true,  L"Contextual app & site guard"},
                        {false, L"Cross-device lockdown & anti-bypass"}
                    },
                    {
                        {true,  L"Topmost reminder & warm pad chime"},
                        {true,  L"1-click target open & 5-minute start"},
                        {true,  L"Contextual app & site guard"},
                        {true,  L"Cross-device lockdown & anti-bypass"}
                    }
                };
                const wchar_t* titles[3] = {L"Gentle", L"Focused", L"Lockdown"};

                const float pop_w = 278.0f;
                const float pop_h = 114.0f;
                const float px = std::clamp(anchor.right - pop_w, m.left + 12.0f, m.right - pop_w - 12.0f);
                const bool place_below = (anchor.bottom + pop_h + 10.0f <= m.bottom);
                const float py = place_below ? (anchor.bottom + 8.0f) : (anchor.top - pop_h - 8.0f);
                D2D1_RECT_F pop = D2D1::RectF(std::floor(px), std::floor(py), std::floor(px + pop_w), std::floor(py + pop_h));

                brush_->SetColor(rgba(2, 6, 14, 0.52f));
                dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(pop.left + 2.0f, pop.top + 4.0f, pop.right + 2.0f, pop.bottom + 4.0f), 10.0f, 10.0f), brush_.Get());

                fill_cached_grad_rrect(pop, 10.0f, grad_modal_.Get());
                brush_->SetColor(kSegActiveRim);
                dc_->DrawRoundedRectangle(inset_rrect(pop, 10.0f, 1.1f), brush_.Get(), 1.1f);

                draw_text(titles[sel_idx], D2D1::RectF(pop.left + 12.0f, pop.top + 8.0f, pop.right - 12.0f, pop.top + 26.0f), fmt_mono_.Get(), kAccentCyan);
                float iy = pop.top + 28.0f;
                for (int k = 0; k < 4; ++k) {
                    const auto& ci = items[sel_idx][k];
                    draw_text(ci.on ? L"✓" : L"×", D2D1::RectF(pop.left + 12.0f, iy, pop.left + 28.0f, iy + 19.0f),
                              fmt_mono_.Get(), ci.on ? kAccentMint : kTextMuted);
                    draw_text(ci.text, D2D1::RectF(pop.left + 28.0f, iy, pop.right - 12.0f, iy + 19.0f),
                              fmt_small_.Get(), ci.on ? kTextPrimary : kTextMuted);
                    iy += 19.5f;
                }
            }
        }
    } else if (modal_ == ModalKind::NewShelfItem) {
        const bool is_edit = !editing_id_.empty();
        draw_text(is_edit ? L"Edit Shelf Item" : L"Add Shelf Item", D2D1::RectF(ml, cy, mr - 36.0f, cy + 28.0f), fmt_h1_.Get(), kTextPrimary);
        draw_button(D2D1::RectF(mr - 28.0f, cy, mr, cy + 28.0f), L"×", "ms_x", 0, [this]() { close_modal(); });
        cy += 38.0f;

        draw_text(L"Shelf", D2D1::RectF(ml, cy, mr, cy + 16.0f), fmt_small_.Get(), kTextSecondary); cy += 19.0f;
        const wchar_t* stabs[4] = {L"Pending", L"To-Watch", L"To-Play", L"Hobbies"};
        const char* stids[4] = {"msk_0", "msk_1", "msk_2", "msk_3"};
        const float sw4 = (mr - ml - 18.0f) / 4.0f;
        for (int i = 0; i < 4; ++i) {
            draw_button(D2D1::RectF(ml + i * (sw4 + 6.0f), cy, ml + i * (sw4 + 6.0f) + sw4, cy + 28.0f),
                        stabs[i], stids[i], comp_shelf_kind_ == i ? 5 : 0, [this, i]() { comp_shelf_kind_ = i; });
        }
        cy += 38.0f;

        draw_text(L"Title", D2D1::RectF(ml, cy, mr - 118.0f, cy + 17.0f), fmt_small_.Get(), kTextSecondary);
        draw_text(L"Progress", D2D1::RectF(mr - 110.0f, cy, mr, cy + 17.0f), fmt_small_.Get(), kTextSecondary);
        cy += 19.0f;
        draw_text_input(D2D1::RectF(ml, cy, mr - 118.0f, cy + 34.0f), TextFieldId::ShelfTitle, in_shelf_title_, L"Title of show, game, hobby, or task");
        draw_text_input(D2D1::RectF(mr - 110.0f, cy, mr, cy + 34.0f), TextFieldId::ShelfProgress, in_shelf_progress_, L"Ep 1");
        cy += 44.0f;

        draw_text(L"First 5-minute step (optional)", D2D1::RectF(ml, cy, mr, cy + 17.0f), fmt_small_.Get(), kTextSecondary); cy += 19.0f;
        draw_text_input(D2D1::RectF(ml, cy, mr, cy + 34.0f), TextFieldId::ShelfTiny, in_shelf_tiny_, L"Start for 5 minutes"); cy += 44.0f;
        draw_text(L"Link or file to open (optional)", D2D1::RectF(ml, cy, mr, cy + 17.0f), fmt_small_.Get(), kTextSecondary); cy += 19.0f;
        draw_text_input(D2D1::RectF(ml, cy, mr - 94.0f, cy + 34.0f), TextFieldId::ShelfLaunch, in_shelf_launch_, L"Web link or local file path");
        draw_button(D2D1::RectF(mr - 86.0f, cy, mr, cy + 34.0f), L"Browse…", "ms_brw", 0, [this]() {
            const std::wstring picked = PlatformWin::browse_file_dialog(hwnd_);
            if (!picked.empty()) in_shelf_launch_ = picked;
        });

        draw_footer_sep(m.bottom - 56.0f);
        draw_button(D2D1::RectF(mr - 220.0f, m.bottom - 44.0f, mr - 96.0f, m.bottom - 14.0f),
                    is_edit ? L"Save Changes" : L"Add Item", "ms_sv", 1, [this]() { submit_active_modal(); }, val_err.empty());
        draw_button(D2D1::RectF(mr - 88.0f, m.bottom - 44.0f, mr, m.bottom - 14.0f), L"Cancel", "ms_cn", 0, [this]() { close_modal(); });
    } else if (modal_ == ModalKind::NewQuota) {
        const bool is_edit = !editing_id_.empty();
        draw_text(is_edit ? L"Edit Limit" : L"Add Limit", D2D1::RectF(ml, cy, mr - 36.0f, cy + 28.0f), fmt_h1_.Get(), kTextPrimary);
        draw_button(D2D1::RectF(mr - 28.0f, cy, mr, cy + 28.0f), L"×", "mq_x", 0, [this]() { close_modal(); });
        cy += 40.0f;
        draw_text(L"Service name", D2D1::RectF(ml, cy, mr, cy + 17.0f), fmt_small_.Get(), kTextSecondary); cy += 19.0f;
        draw_text_input(D2D1::RectF(ml, cy, mr, cy + 34.0f), TextFieldId::QuotaName, in_quota_name_, L"Short-Form Video"); cy += 44.0f;
        draw_text(L"Domains or apps", D2D1::RectF(ml, cy, mr, cy + 17.0f), fmt_small_.Get(), kTextSecondary); cy += 19.0f;
        draw_text_input(D2D1::RectF(ml, cy, mr, cy + 34.0f), TextFieldId::QuotaLinks, in_quota_links_, L"x.com, tiktok.com, discord.exe"); cy += 44.0f;

        draw_text(L"Daily limit", D2D1::RectF(ml, cy, mr, cy + 17.0f), fmt_small_.Get(), kTextSecondary); cy += 19.0f;
        const int cur_mins = [&]() { try { return std::stoi(PlatformWin::to_utf8(in_quota_mins_)); } catch (...) { return -1; } }();
        const int q_vals[4] = {0, 15, 30, 60};
        const wchar_t* q_lbls[4] = {L"Block Always", L"15 min", L"30 min", L"60 min"};
        const char* q_ids[4] = {"mqp_0", "mqp_1", "mqp_2", "mqp_3"};
        const float q_w0 = 132.0f;
        const float q_wr = (mr - ml - q_w0 - 18.0f) / 3.0f;
        float qx = ml;
        for (int i = 0; i < 4; ++i) {
            const float bw = (i == 0) ? q_w0 : q_wr;
            const bool active = (cur_mins == q_vals[i]);
            draw_button(D2D1::RectF(qx, cy, qx + bw, cy + 28.0f), q_lbls[i], q_ids[i],
                        active ? 5 : 0, [this, v = q_vals[i]]() {
                in_quota_mins_ = std::to_wstring(v);
            });
            qx += bw + 6.0f;
        }
        cy += 36.0f;

        draw_text_input(D2D1::RectF(ml, cy, ml + 104.0f, cy + 34.0f), TextFieldId::QuotaMins, in_quota_mins_, L"0");
        draw_text(L"minutes per day (0 blocks always; resets at 04:00)",
                  D2D1::RectF(ml + 116.0f, cy, mr, cy + 34.0f), fmt_small_.Get(), kTextMuted);
        cy += 42.0f;
        if (show_err) draw_inline_message(D2D1::RectF(ml, cy, mr, cy + 32.0f), val_err, 2);

        draw_footer_sep(m.bottom - 56.0f);
        draw_button(D2D1::RectF(mr - 220.0f, m.bottom - 44.0f, mr - 96.0f, m.bottom - 14.0f),
                    is_edit ? L"Save Changes" : L"Save Limit", "mq_sv", 1, [this]() { submit_active_modal(); }, val_err.empty());
        draw_button(D2D1::RectF(mr - 88.0f, m.bottom - 44.0f, mr, m.bottom - 14.0f), L"Cancel", "mq_cn", 0, [this]() { close_modal(); });
    } else if (modal_ == ModalKind::SoftBlockEnd) {
        draw_text(L"Block Complete", D2D1::RectF(ml, cy, mr, cy + 20.0f), fmt_small_.Get(), kAccentMint); cy += 22.0f;
        draw_text(to_wide(sched_.session().active ? sched_.session().title : "Focus Block"), D2D1::RectF(ml, cy, mr, cy + 30.0f), fmt_h1_.Get(), kTextPrimary); cy += 38.0f;
        draw_text(L"Extend for 15 minutes to keep flowing, or wrap up this block.", D2D1::RectF(ml, cy, mr, cy + 24.0f), fmt_body_.Get(), kTextSecondary);

        draw_footer_sep(m.bottom - 58.0f);
        draw_button(D2D1::RectF(mr - 294.0f, m.bottom - 46.0f, mr - 134.0f, m.bottom - 14.0f), L"Extend 15 min", "se_fl", 0, [this]() {
            sched_.extend_minutes(15);
            close_modal();
            refresh_sightline();
        });
        draw_button(D2D1::RectF(mr - 126.0f, m.bottom - 46.0f, mr, m.bottom - 14.0f), L"Complete Block", "se_wr", 1, [this]() {
            sched_.complete_active(now_epoch(), settings_.daily_reset_hour);
            ++telemetry_.shipped_blocks_total;
            telemetry_dirty_ = true;
            persist_telemetry();
            reload_cache();
            close_modal();
            auto after = sched_.fire_anchor_event(TriggerType::AfterBlock, now_epoch());
            if (!after.empty()) dispatch_reminders(after);
        });
    } else if (modal_ == ModalKind::BarrierTriage) {
        draw_text(L"Adjust Block", D2D1::RectF(ml, cy, mr - 36.0f, cy + 28.0f), fmt_h1_.Get(), kTextPrimary);
        draw_button(D2D1::RectF(mr - 28.0f, cy, mr, cy + 28.0f), L"×", "bt_x", 0, [this]() { close_modal(); });
        cy += 38.0f;
        draw_text(L"Choose a lighter option without losing progress:", D2D1::RectF(ml, cy, mr, cy + 22.0f), fmt_small_.Get(), kTextSecondary); cy += 30.0f;
        draw_button(D2D1::RectF(ml, cy, mr, cy + 36.0f), L"Shrink to 10-Minute Step", "bt1", 1, [this]() {
            sched_.session().remaining_seconds = 600; sched_.session().total_seconds = 600; sched_.session().running = true;
            close_modal(); refresh_sightline();
        }); cy += 44.0f;
        draw_button(D2D1::RectF(ml, cy, mr, cy + 36.0f), L"Switch to 20-Minute Sprint", "bt3", 0, [this]() {
            sched_.session().remaining_seconds = 1200; sched_.session().total_seconds = 1200; sched_.session().running = true;
            close_modal(); refresh_sightline();
        }); cy += 44.0f;
        draw_button(D2D1::RectF(ml, cy, mr, cy + 36.0f), L"Pause Block for Now", "bt2", 0, [this]() {
            sched_.pause(); close_modal(); refresh_sightline();
        });
    } else if (modal_ == ModalKind::ShutdownRitual) {
        if (!shutdown_show_sugg_) {
            draw_text(L"Park & Close", D2D1::RectF(ml, cy, mr - 36.0f, cy + 28.0f), fmt_h1_.Get(), kTextPrimary);
            draw_button(D2D1::RectF(mr - 28.0f, cy, mr, cy + 28.0f), L"×", "sd_x", 0, [this]() { close_modal(); });
            cy += 42.0f;
            int open_cnt = 0;
            for (const auto& t : tasks_) if (!t.completed && t.bucket == LifeBucket::Work) ++open_cnt;
            draw_glass_well(D2D1::RectF(ml, cy, mr, cy + 56.0f), false, 10.0f);
            const std::wstring msg = (open_cnt == 0)
                ? L"No unfinished work blocks remain. Enter Off-Duty mode for the evening."
                : (std::to_wstring(open_cnt) + (open_cnt == 1 ? L" unfinished work block" : L" unfinished work blocks") + L" will be parked for tomorrow.");
            draw_text(msg, D2D1::RectF(ml + 14.0f, cy, mr - 14.0f, cy + 56.0f), fmt_body_.Get(), kTextSecondary);

            draw_footer_sep(m.bottom - 58.0f);
            draw_button(D2D1::RectF(mr - 266.0f, m.bottom - 46.0f, mr - 96.0f, m.bottom - 14.0f), L"Enter Off-Duty Mode", "sd_go", 1, [this]() {
                const int64_t now_s = now_epoch();
                for (const auto& t : tasks_) if (!t.completed && t.bucket == LifeBucket::Work) db_.set_task_status(t.id, "parked_tomorrow");
                sched_.stop_active(now_s, settings_.daily_reset_hour, /*log_partial=*/true);
                if (!settings_.off_duty) {
                    db_.add_milestone_event(MilestoneEvent{
                        0, SqliteStore::compute_day_bucket(now_s, settings_.daily_reset_hour),
                        now_s, "off_duty", "Off-Duty Mode", ""
                    });
                }
                settings_.off_duty = true;
                persist_settings();
                reload_cache();
                play_pad_preview(settings_.default_pad);
                if (sched_.pick_free_time_suggestion(true, 60, suggestion_idx_).has_value()) shutdown_show_sugg_ = true;
                else { close_modal(); }
            });
            draw_button(D2D1::RectF(mr - 88.0f, m.bottom - 46.0f, mr, m.bottom - 14.0f), L"Cancel", "sd_cn", 0, [this]() { close_modal(); });
        } else {
            auto pick = sched_.pick_free_time_suggestion(true, 60, suggestion_idx_);
            draw_text(L"Optional Activity", D2D1::RectF(ml, cy, mr - 36.0f, cy + 28.0f), fmt_h1_.Get(), kTextPrimary);
            draw_button(D2D1::RectF(mr - 28.0f, cy, mr, cy + 28.0f), L"×", "sde_x", 0, [this]() { shutdown_show_sugg_ = false; close_modal(); });
            cy += 42.0f;
            if (pick.has_value()) {
                draw_glass_well(D2D1::RectF(ml, cy, mr, cy + 72.0f), true, 10.0f);
                if (!pick->progress_cursor.empty()) {
                    const float pw = std::clamp(static_cast<float>(pick->progress_cursor.size()) * 7.2f + 18.0f, 48.0f, 92.0f);
                    draw_text(to_wide(pick->title), D2D1::RectF(ml + 14.0f, cy + 10.0f, mr - pw - 22.0f, cy + 36.0f), fmt_h2_.Get(), kTextPrimary);
                    draw_pill(D2D1::RectF(mr - pw - 14.0f, cy + 13.0f, mr - 14.0f, cy + 33.0f),
                              to_wide(pick->progress_cursor), rgba(84, 174, 255, 0.16f), kAccentCyan);
                } else {
                    draw_text(to_wide(pick->title), D2D1::RectF(ml + 14.0f, cy + 10.0f, mr - 14.0f, cy + 36.0f), fmt_h2_.Get(), kTextPrimary);
                }
                draw_text(to_wide(std::to_string(pick->est_minutes) + " min"),
                          D2D1::RectF(ml + 14.0f, cy + 40.0f, ml + 72.0f, cy + 62.0f), fmt_mono_.Get(), kTextMuted);
                if (!pick->tiny_action.empty()) {
                    draw_text(to_wide(pick->tiny_action),
                              D2D1::RectF(ml + 74.0f, cy + 40.0f, mr - 14.0f, cy + 62.0f), fmt_small_.Get(), kTextSecondary);
                }
            }
            draw_footer_sep(m.bottom - 58.0f);
            if (pick.has_value()) {
                draw_button(D2D1::RectF(ml, m.bottom - 46.0f, ml + 96.0f, m.bottom - 14.0f), L"↻ Another", "sde_nx", 0, [this]() { ++suggestion_idx_; });
                draw_button(D2D1::RectF(mr - 216.0f, m.bottom - 46.0f, mr - 104.0f, m.bottom - 14.0f), L"Open Now", "sde_go", 1, [this, item = *pick]() {
                    shutdown_show_sugg_ = false; close_modal();
                    if (!item.launch_target.empty()) PlatformWin::launch_target(item.launch_target);
                });
            }
            draw_button(D2D1::RectF(mr - 96.0f, m.bottom - 46.0f, mr, m.bottom - 14.0f), L"Close", "sde_ch", 0, [this]() {
                shutdown_show_sugg_ = false; close_modal();
            });
        }
    } else if (modal_ == ModalKind::EmergencyExit) {
        draw_text(L"Emergency Exit", D2D1::RectF(ml, cy, mr - 200.0f, cy + 28.0f), fmt_h1_.Get(), kTextPrimary);
        draw_button(D2D1::RectF(mr - 196.0f, cy, mr - 96.0f, cy + 28.0f), L"Utility Access", "ex_u0", exit_tab_ == 0 ? 5 : 0, [this]() { exit_tab_ = 0; focused_field_ = TextFieldId::None; });
        draw_button(D2D1::RectF(mr - 90.0f, cy, mr, cy + 28.0f), L"Full Exit", "ex_f", exit_tab_ == 1 ? 5 : 0, [this]() { exit_tab_ = 1; focused_field_ = TextFieldId::ExitReason; });
        cy += 42.0f;

        if (exit_tab_ == 0) {
            draw_text(L"Temporary 30-minute utility access", D2D1::RectF(ml, cy, mr, cy + 22.0f), fmt_h2_.Get(), kAccentCyan); cy += 28.0f;
            draw_text(L"Allows calls, email, maps, transit, and banking while keeping entertainment locked.", D2D1::RectF(ml, cy, mr, cy + 24.0f), fmt_small_.Get(), kTextSecondary); cy += 28.0f;
            if (utility_unlock_until_epoch_ > now_epoch()) {
                const int rem_m = std::max(1, static_cast<int>((utility_unlock_until_epoch_ - now_epoch() + 59) / 60));
                draw_inline_message(D2D1::RectF(ml, cy, mr, cy + 34.0f), L"Already active (" + std::to_wstring(rem_m) + L" min remaining)", 3);
            }
            draw_footer_sep(m.bottom - 58.0f);
            draw_button(D2D1::RectF(mr - 256.0f, m.bottom - 46.0f, mr - 96.0f, m.bottom - 14.0f), L"Unlock for 30 min", "ex_go0", 1, [this]() {
                utility_unlock_until_epoch_ = now_epoch() + 1800;
                close_modal();
                show_toast(L"Utility access unlocked for 30 minutes");
            });
        } else {
            draw_text(L"Reason (saved to Coach Digest)", D2D1::RectF(ml, cy, mr, cy + 18.0f), fmt_small_.Get(), kTextSecondary); cy += 22.0f;
            draw_text_input(D2D1::RectF(ml, cy, mr, cy + 36.0f), TextFieldId::ExitReason, in_exit_reason_, L"Brief note on why the session ended early"); cy += 44.0f;
            if (!exits_.empty()) {
                draw_glass_well(D2D1::RectF(ml, cy, mr, cy + 40.0f), false, 8.0f);
                draw_text(to_wide(exits_.front().timestamp),
                          D2D1::RectF(ml + 12.0f, cy, ml + 120.0f, cy + 40.0f), fmt_mono_.Get(), kTextMuted);
                draw_text(to_wide(exits_.front().justification),
                          D2D1::RectF(ml + 124.0f, cy, mr - 12.0f, cy + 40.0f), fmt_small_.Get(), kTextSecondary);
            }
            const bool can_exit = PlatformWin::to_utf8(in_exit_reason_).size() >= 4;
            draw_footer_sep(m.bottom - 58.0f);
            draw_button(D2D1::RectF(mr - 238.0f, m.bottom - 46.0f, mr - 96.0f, m.bottom - 14.0f), L"End Active Block", "ex_gof", 3, [this]() {
                const std::string reason = PlatformWin::to_utf8(in_exit_reason_);
                if (reason.size() < 4) return;
                const std::vector<EmergencyExitRecord> prior = exits_;
                const bool is_repeat = !prior.empty();
                const std::string task_title = sched_.session().active ? sched_.session().title : "General";
                const int64_t row_id = db_.add_emergency_exit_returning_id({
                    now_timestamp_short(),
                    task_title,
                    reason,
                    is_repeat
                });
                sched_.stop_active(now_epoch(), settings_.daily_reset_hour, /*log_partial=*/true);
                reload_cache();
                close_modal();
                if (is_repeat) {
                    refresh_gemini_key_status();
                    dispatch_async_hydrogen_exit_reflection(row_id, task_title, reason, prior);
                }
            }, can_exit);
        }
        draw_button(D2D1::RectF(mr - 88.0f, m.bottom - 46.0f, mr, m.bottom - 14.0f), L"Cancel", "ex_c", 0, [this]() { close_modal(); });
    } else if (modal_ == ModalKind::CalibrateMouse) {
        draw_text(L"Calibrate Mouse Sensitivity", D2D1::RectF(ml, cy, mr - 36.0f, cy + 26.0f), fmt_h1_.Get(), kTextPrimary);
        draw_button(D2D1::RectF(mr - 28.0f, cy, mr, cy + 26.0f), L"×", "cm_x", 0, [this]() { close_modal(); });
        cy += 36.0f;

        draw_text(L"Common presets (DPI)", D2D1::RectF(ml, cy, mr, cy + 16.0f), fmt_small_.Get(), kTextSecondary); cy += 18.0f;
        const int presets[6] = {400, 800, 1000, 1200, 1600, 3200};
        const char* pids[6] = {"cp_0", "cp_1", "cp_2", "cp_3", "cp_4", "cp_5"};
        const float pw = (mr - ml - 30.0f) / 6.0f;
        const int cur_val = [&]() { try { return std::stoi(PlatformWin::to_utf8(in_mouse_cpi_)); } catch (...) { return 800; } }();
        for (int i = 0; i < 6; ++i) {
            const float px = ml + i * (pw + 6.0f);
            draw_button(D2D1::RectF(px, cy, px + pw, cy + 28.0f), std::to_wstring(presets[i]), pids[i],
                        (cur_val == presets[i]) ? 5 : 0, [this, v = presets[i]]() {
                in_mouse_cpi_ = std::to_wstring(v);
                cal_measured_cpi_ = static_cast<double>(v);
            });
        }
        cy += 38.0f;

        draw_text(L"Physical reference distance", D2D1::RectF(ml, cy, mr, cy + 16.0f), fmt_small_.Get(), kTextSecondary); cy += 18.0f;
        const wchar_t* refs[3] = {L"10 cm (Ruler)", L"8.56 cm (Card)", L"1 in (2.54 cm)"};
        const char* rids[3] = {"cr_0", "cr_1", "cr_2"};
        const double ref_inches[3] = {10.0 / 2.54, 8.56 / 2.54, 1.0};
        const float rw = (mr - ml - 12.0f) / 3.0f;
        for (int i = 0; i < 3; ++i) {
            const float rx = ml + i * (rw + 6.0f);
            draw_button(D2D1::RectF(rx, cy, rx + rw, cy + 28.0f), refs[i], rids[i], (cal_ref_idx_ == i) ? 5 : 0, [this, i]() { cal_ref_idx_ = i; });
        }
        cy += 38.0f;

        const bool measuring = win_tel_.is_calibrating();
        D2D1_RECT_F rbox = D2D1::RectF(ml, cy, mr, cy + 68.0f);
        draw_glass_well(rbox, measuring, 10.0f);
        const double straight_cnt = win_tel_.calibration_straight_counts();
        const double live_cpi = (straight_cnt >= 20.0) ? std::clamp(straight_cnt / ref_inches[cal_ref_idx_ % 3], 100.0, 30000.0) : cal_measured_cpi_;

        if (measuring) {
            draw_text(L"Slide mouse straight across the reference, then stop (or press Space).",
                      D2D1::RectF(rbox.left + 14.0f, rbox.top + 8.0f, rbox.right - 14.0f, rbox.top + 28.0f), fmt_small_.Get(), kAccentMint);
            wchar_t cnt_buf[48]{};
            wchar_t est_buf[48]{};
            std::swprintf(cnt_buf, 48, L"Raw counts: %.0f", straight_cnt);
            std::swprintf(est_buf, 48, L"Estimated: %.0f DPI", live_cpi);
            draw_text(cnt_buf, D2D1::RectF(rbox.left + 14.0f, rbox.top + 32.0f, (rbox.left + rbox.right) * 0.5f, rbox.bottom - 8.0f), fmt_h2_.Get(), kTextSecondary);
            draw_text(est_buf, D2D1::RectF((rbox.left + rbox.right) * 0.5f, rbox.top + 32.0f, rbox.right - 14.0f, rbox.bottom - 8.0f), fmt_h2_.Get(), kTextPrimary);
        } else {
            draw_text(L"Place mouse at the start mark, select Start Measuring, slide straight, and stop.",
                      D2D1::RectF(rbox.left + 14.0f, rbox.top + 8.0f, rbox.right - 14.0f, rbox.top + 28.0f), fmt_small_.Get(), kTextSecondary);
            wchar_t mbuf[96]{};
            if (cal_measured_cpi_ >= 100.0) {
                std::swprintf(mbuf, 96, L"Measured: %.0f DPI (select Save to apply)", cal_measured_cpi_);
            } else {
                std::swprintf(mbuf, 96, L"Active setting: %d DPI", static_cast<int>(std::round(settings_.mouse_cpi)));
            }
            draw_text(mbuf, D2D1::RectF(rbox.left + 14.0f, rbox.top + 34.0f, rbox.right - 14.0f, rbox.bottom - 8.0f), fmt_mono_.Get(), kAccentCyan);
        }
        cy += 78.0f;

        draw_text_input(D2D1::RectF(ml, cy, ml + 124.0f, cy + 34.0f), TextFieldId::MouseCpiInput, in_mouse_cpi_, L"800");
        draw_text(L"DPI", D2D1::RectF(ml + 132.0f, cy, ml + 170.0f, cy + 34.0f), fmt_mono_.Get(), kTextMuted);
        draw_button(D2D1::RectF(mr - 168.0f, cy, mr, cy + 34.0f), measuring ? L"Stop Measuring" : L"Start Measuring", "cm_meas",
                    measuring ? 3 : 0, [this, ref_inches]() {
            if (!win_tel_.is_calibrating()) {
                cal_measured_cpi_ = 0.0;
                win_tel_.start_calibration();
                animating_ = true;
            } else {
                const double counts = win_tel_.calibration_straight_counts();
                win_tel_.stop_calibration();
                if (counts >= 40.0) {
                    cal_measured_cpi_ = std::clamp(counts / ref_inches[cal_ref_idx_ % 3], 100.0, 30000.0);
                    in_mouse_cpi_ = std::to_wstring(static_cast<int>(std::round(cal_measured_cpi_)));
                } else {
                    show_toast(L"Move the mouse farther across the reference to measure.");
                }
            }
        });
        cy += 42.0f;
        if (show_err) draw_inline_message(D2D1::RectF(ml, cy, mr, cy + 32.0f), val_err, 2);

        draw_footer_sep(m.bottom - 56.0f);
        draw_button(D2D1::RectF(mr - 208.0f, m.bottom - 44.0f, mr - 96.0f, m.bottom - 14.0f), L"Save", "cm_sv", 1, [this]() { submit_active_modal(); }, val_err.empty());
        draw_button(D2D1::RectF(mr - 88.0f, m.bottom - 44.0f, mr, m.bottom - 14.0f), L"Cancel", "cm_cn", 0, [this]() { close_modal(); });
    } else if (modal_ == ModalKind::ConfirmClearData) {
        draw_text(L"Delete All Local Data", D2D1::RectF(ml, cy, mr - 36.0f, cy + 28.0f), fmt_h1_.Get(), kTextPrimary);
        draw_button(D2D1::RectF(mr - 28.0f, cy, mr, cy + 28.0f), L"×", "cd_x", 0, [this]() { close_modal(); });
        cy += 42.0f;

        draw_inline_message(D2D1::RectF(ml, cy, mr, cy + 44.0f),
                            L"Permanently delete all blocks, habits, shelf items, quotas, and statistics?", 2);
        cy += 54.0f;
        draw_text(L"This action cannot be undone.", D2D1::RectF(ml + 4.0f, cy, mr, cy + 22.0f), fmt_small_.Get(), kTextSecondary);

        draw_footer_sep(m.bottom - 58.0f);
        draw_button(D2D1::RectF(mr - 236.0f, m.bottom - 46.0f, mr - 96.0f, m.bottom - 14.0f), L"Delete All Data", "cd_go", 3, [this]() { submit_active_modal(); });
        draw_button(D2D1::RectF(mr - 88.0f, m.bottom - 46.0f, mr, m.bottom - 14.0f), L"Cancel", "cd_cn", 0, [this]() { close_modal(); });
    } else if (modal_ == ModalKind::CategoryRules) {
        draw_text(L"Activity Categories", D2D1::RectF(ml, cy, mr - 36.0f, cy + 28.0f), fmt_h1_.Get(), kTextPrimary);
        draw_button(D2D1::RectF(mr - 28.0f, cy, mr, cy + 28.0f), L"×", "cr_x", 0, [this]() { close_modal(); });
        cy += 38.0f;

        const float footer_top = m.bottom - 56.0f;
        modal_body_clip_ = D2D1::RectF(m.left + 4.0f, cy, m.right - 4.0f, footer_top - 4.0f);
        modal_viewport_h_ = std::max(80.0f, modal_body_clip_.bottom - modal_body_clip_.top);
        const bool has_mscroll = (modal_content_h_ > modal_viewport_h_ + 2.0f);
        const float br = has_mscroll ? (mr - 10.0f) : mr;

        dc_->PushAxisAlignedClip(modal_body_clip_, D2D1_ANTIALIAS_MODE_ALIASED);
        modal_clipping_hits_ = true;

        const float body_start_y = modal_body_clip_.top + 2.0f - modal_scroll_y_;
        cy = body_start_y;

        if (category_rules_.empty()) {
            draw_placeholder_message(
                D2D1::RectF(ml, cy, br, cy + modal_viewport_h_ - 8.0f),
                L"No custom category rules",
                L"Override default categories or click any category badge in Top Apps and Top Websites.",
                L"Add Rule…", "cr_emp_add", [this]() { open_modal(ModalKind::EditCategoryRule); });
            cy += modal_viewport_h_;
        } else {
            for (const auto& r : category_rules_) {
                D2D1_RECT_F row = D2D1::RectF(ml, cy, br, cy + 48.0f);
                draw_glass_well(row, false, 8.0f);

                const wchar_t* flbl = L"Any";
                if (r.match_field == "exe") flbl = L"App";
                else if (r.match_field == "domain") flbl = L"Website";
                else if (r.match_field == "title") flbl = L"Title";

                draw_text(to_wide(r.pattern), D2D1::RectF(row.left + 12.0f, row.top + 6.0f, row.right - 208.0f, row.top + 24.0f), fmt_body_.Get(), kTextPrimary);
                draw_text(flbl, D2D1::RectF(row.left + 12.0f, row.top + 24.0f, row.right - 208.0f, row.bottom - 4.0f), fmt_small_.Get(), kTextMuted);

                const D2D1_COLOR_F pcol = (r.category == "Mindless Drift") ? kAccentPink
                    : (r.bucket == LifeBucket::Hobby ? kAccentCyan : (r.bucket == LifeBucket::Fun ? kAccentMint : kAccentSapphire));
                draw_pill(D2D1::RectF(row.right - 200.0f, row.top + 13.0f, row.right - 98.0f, row.bottom - 13.0f),
                          to_wide(r.category), D2D1_COLOR_F{pcol.r, pcol.g, pcol.b, 0.16f}, pcol);

                draw_button_dyn(D2D1::RectF(row.right - 90.0f, row.top + 10.0f, row.right - 44.0f, row.bottom - 10.0f), L"Edit", "cre_" + r.id, 0, [this, copy = r]() {
                    return_to_categories_modal_ = true;
                    open_edit_category_rule(copy);
                });
                draw_button_dyn(D2D1::RectF(row.right - 38.0f, row.top + 10.0f, row.right - 8.0f, row.bottom - 10.0f), L"×", "crd_" + r.id, 6, [this, copy = r]() {
                    undo_kind_ = UndoKind::CategoryRule;
                    undo_cat_rule_ = copy;
                    db_.delete_category_rule(copy.id);
                    reclassify_and_refresh();
                    show_toast(L"Category rule removed", /*with_undo=*/true);
                });
                cy += 54.0f;
            }
        }

        modal_content_h_ = std::max(0.0f, (cy - body_start_y) + 6.0f);
        modal_clipping_hits_ = false;
        dc_->PopAxisAlignedClip();

        if (modal_content_h_ > modal_viewport_h_ + 2.0f) {
            const float track_h = modal_body_clip_.bottom - modal_body_clip_.top;
            const float thumb_h = std::max(24.0f, track_h * (modal_viewport_h_ / modal_content_h_));
            const float ratio = std::clamp(modal_scroll_y_ / std::max(1.0f, modal_content_h_ - modal_viewport_h_), 0.0f, 1.0f);
            const float ty = modal_body_clip_.top + ratio * (track_h - thumb_h);
            modal_scrollbar_track_ = D2D1::RectF(m.right - 13.0f, modal_body_clip_.top, m.right - 8.0f, modal_body_clip_.bottom);
            D2D1_RECT_F thumb = D2D1::RectF(m.right - 13.0f, ty, m.right - 8.0f, ty + thumb_h);
            brush_->SetColor(dragging_modal_scrollbar_ ? rgba(180, 224, 255, 0.55f) : rgba(180, 220, 255, 0.30f));
            dc_->FillRoundedRectangle(D2D1::RoundedRect(thumb, 2.5f, 2.5f), brush_.Get());
        } else {
            modal_scrollbar_track_ = D2D1::RectF(0, 0, 0, 0);
        }

        draw_footer_sep(footer_top);
        draw_button(D2D1::RectF(mr - 208.0f, m.bottom - 44.0f, mr - 96.0f, m.bottom - 14.0f), L"Add Rule…", "cr_add", 1, [this]() {
            return_to_categories_modal_ = true;
            open_modal(ModalKind::EditCategoryRule);
        });
        draw_button(D2D1::RectF(mr - 88.0f, m.bottom - 44.0f, mr, m.bottom - 14.0f), L"Close", "cr_cl", 0, [this]() { close_modal(); });
    } else if (modal_ == ModalKind::EditCategoryRule) {
        const bool is_edit = !editing_id_.empty();
        draw_text(is_edit ? L"Edit Category Rule" : L"Categorize Activity", D2D1::RectF(ml, cy, mr - 36.0f, cy + 28.0f), fmt_h1_.Get(), kTextPrimary);
        draw_button(D2D1::RectF(mr - 28.0f, cy, mr, cy + 28.0f), L"×", "ce_x", 0, [this]() { close_modal(); });
        cy += 40.0f;

        draw_text(L"Match app, website, or keyword", D2D1::RectF(ml, cy, mr, cy + 17.0f), fmt_small_.Get(), kTextSecondary); cy += 19.0f;
        draw_text_input(D2D1::RectF(ml, cy, mr, cy + 34.0f), TextFieldId::CatPattern, in_cat_pattern_, L"Discord.exe, youtube.com, or Blender"); cy += 44.0f;

        draw_text(L"Match against", D2D1::RectF(ml, cy, mr, cy + 17.0f), fmt_small_.Get(), kTextSecondary); cy += 19.0f;
        const wchar_t* flbls[4] = {L"Any", L"App", L"Website", L"Title"};
        const char* fids[4] = {"cf_0", "cf_1", "cf_2", "cf_3"};
        const float fw4 = (mr - ml - 18.0f) / 4.0f;
        for (int i = 0; i < 4; ++i) {
            draw_button(D2D1::RectF(ml + i * (fw4 + 6.0f), cy, ml + i * (fw4 + 6.0f) + fw4, cy + 28.0f),
                        flbls[i], fids[i], comp_cat_field_ == i ? 5 : 0, [this, i]() { comp_cat_field_ = i; });
        }
        cy += 38.0f;

        draw_text(L"Life bucket", D2D1::RectF(ml, cy, mr, cy + 17.0f), fmt_small_.Get(), kTextSecondary); cy += 19.0f;
        const wchar_t* blbls[4] = {L"Work", L"Hobby", L"Fun", L"Mindless Drift"};
        const char* bids[4] = {"cb_0", "cb_1", "cb_2", "cb_3"};
        const float bw_drift = 128.0f;
        const float bw_oth = (mr - ml - bw_drift - 18.0f) / 3.0f;
        float bx = ml;
        for (int i = 0; i < 4; ++i) {
            const float bw = (i == 3) ? bw_drift : bw_oth;
            draw_button(D2D1::RectF(bx, cy, bx + bw, cy + 28.0f), blbls[i], bids[i],
                        comp_cat_bucket_ == i ? 5 : 0, [this, i, lbl = blbls[i]]() {
                const bool was_default = (in_cat_name_.empty() || in_cat_name_ == L"Work" || in_cat_name_ == L"Hobby" ||
                                          in_cat_name_ == L"Fun" || in_cat_name_ == L"Mindless Drift" ||
                                          in_cat_name_ == L"Communication" || in_cat_name_ == L"System" ||
                                          in_cat_name_ == L"Uncategorized");
                comp_cat_bucket_ = i;
                if (was_default) in_cat_name_ = lbl;
            });
            bx += bw + 6.0f;
        }
        cy += 38.0f;

        draw_text(L"Category label (shown in charts & breakdowns)", D2D1::RectF(ml, cy, mr, cy + 17.0f), fmt_small_.Get(), kTextSecondary); cy += 19.0f;
        draw_text_input(D2D1::RectF(ml, cy, mr, cy + 34.0f), TextFieldId::CatName, in_cat_name_, L"Work, Study, 3D Art, Gaming, or Mindless Drift");
        cy += 42.0f;
        if (show_err) draw_inline_message(D2D1::RectF(ml, cy, mr, cy + 32.0f), val_err, 2);

        draw_footer_sep(m.bottom - 56.0f);
        draw_button(D2D1::RectF(mr - 220.0f, m.bottom - 44.0f, mr - 96.0f, m.bottom - 14.0f),
                    is_edit ? L"Save Changes" : L"Save Rule", "ce_sv", 1, [this]() { submit_active_modal(); }, val_err.empty());
        draw_button(D2D1::RectF(mr - 88.0f, m.bottom - 44.0f, mr, m.bottom - 14.0f), L"Cancel", "ce_cn", 0, [this]() { close_modal(); });
    } else if (modal_ == ModalKind::ProgressGoals) {
        draw_text(L"Progress Goals", D2D1::RectF(ml, cy, mr - 36.0f, cy + 28.0f), fmt_h1_.Get(), kTextPrimary);
        draw_button(D2D1::RectF(mr - 28.0f, cy, mr, cy + 28.0f), L"×", "pg_x", 0, [this]() { close_modal(); });
        cy += 40.0f;

        draw_text(L"Rolling window", D2D1::RectF(ml, cy, mr, cy + 17.0f), fmt_small_.Get(), kTextSecondary);
        cy += 19.0f;
        const int wins[3] = {14, 20, 30};
        const wchar_t* wlbls[3] = {L"14 days", L"20 days", L"30 days"};
        const char* wids[3] = {"pgw_0", "pgw_1", "pgw_2"};
        const float bw3 = (mr - ml - 12.0f) / 3.0f;
        for (int i = 0; i < 3; ++i) {
            draw_button(D2D1::RectF(ml + i * (bw3 + 6.0f), cy, ml + i * (bw3 + 6.0f) + bw3, cy + 28.0f),
                        wlbls[i], wids[i], comp_goal_window_ == wins[i] ? 5 : 0,
                        [this, v = wins[i]]() { comp_goal_window_ = v; });
        }
        cy += 40.0f;

        draw_text(L"Consistency goal", D2D1::RectF(ml, cy, mr, cy + 17.0f), fmt_small_.Get(), kTextSecondary);
        cy += 19.0f;
        const int tgts[4] = {0, 60, 75, 85};
        const wchar_t* tlbls[4] = {L"Off", L"60%", L"75%", L"85%"};
        const char* tids[4] = {"pgt_0", "pgt_1", "pgt_2", "pgt_3"};
        const float bw4 = (mr - ml - 18.0f) / 4.0f;
        for (int i = 0; i < 4; ++i) {
            draw_button(D2D1::RectF(ml + i * (bw4 + 6.0f), cy, ml + i * (bw4 + 6.0f) + bw4, cy + 28.0f),
                        tlbls[i], tids[i], comp_goal_target_pct_ == tgts[i] ? 5 : 0,
                        [this, v = tgts[i]]() { comp_goal_target_pct_ = v; });
        }
        cy += 33.0f;
        {
            std::wstring goal_desc;
            if (comp_goal_target_pct_ <= 0) {
                goal_desc = L"Counts active days across the rolling window without a percentage target.";
            } else {
                const int req_days = std::clamp((comp_goal_window_ * comp_goal_target_pct_ + 50) / 100, 1, comp_goal_window_);
                const int rest_days = std::max(0, comp_goal_window_ - req_days);
                goal_desc = std::to_wstring(req_days) + L" of " + std::to_wstring(comp_goal_window_) +
                            L" days meets the goal, leaving " + std::to_wstring(rest_days) +
                            (rest_days == 1 ? L" open rest day." : L" open rest days.");
            }
            draw_text(goal_desc, D2D1::RectF(ml, cy, mr, cy + 18.0f), fmt_small_.Get(), kTextMuted);
        }
        cy += 28.0f;

        draw_text(L"Daily active baseline", D2D1::RectF(ml, cy, mr, cy + 17.0f), fmt_small_.Get(), kTextSecondary);
        cy += 19.0f;
        const int bases[4] = {5, 15, 30, 45};
        const wchar_t* blbls[4] = {L"5 min", L"15 min", L"30 min", L"45 min"};
        const char* bids[4] = {"pgb_0", "pgb_1", "pgb_2", "pgb_3"};
        for (int i = 0; i < 4; ++i) {
            draw_button(D2D1::RectF(ml + i * (bw4 + 6.0f), cy, ml + i * (bw4 + 6.0f) + bw4, cy + 28.0f),
                        blbls[i], bids[i], comp_goal_baseline_min_ == bases[i] ? 5 : 0,
                        [this, v = bases[i]]() { comp_goal_baseline_min_ = v; });
        }
        cy += 33.0f;
        draw_text(L"A day qualifies with any completed block, habit, or at least " +
                  std::to_wstring(comp_goal_baseline_min_) + L" min of Work or Hobby.",
                  D2D1::RectF(ml, cy, mr, cy + 18.0f), fmt_small_.Get(), kTextMuted);

        draw_footer_sep(m.bottom - 56.0f);
        draw_button(D2D1::RectF(mr - 208.0f, m.bottom - 44.0f, mr - 96.0f, m.bottom - 14.0f),
                    L"Save Goals", "pg_sv", 1, [this]() { submit_active_modal(); });
        draw_button(D2D1::RectF(mr - 88.0f, m.bottom - 44.0f, mr, m.bottom - 14.0f), L"Cancel", "pg_cn", 0, [this]() { close_modal(); });
    } else if (modal_ == ModalKind::GuardAppeal) {
        draw_text(L"Appeal to Tier 4", D2D1::RectF(ml, cy, mr - 36.0f, cy + 28.0f), fmt_h1_.Get(), kTextPrimary);
        draw_button(D2D1::RectF(mr - 28.0f, cy, mr, cy + 28.0f), L"×", "ga_x", 0, [this]() { close_modal(); });
        cy += 38.0f;

        GuardTarget atgt{};
        atgt.app_exe = appeal_event_.app_exe;
        atgt.domain = appeal_event_.domain;
        atgt.url = appeal_event_.url;
        atgt.window_title = appeal_event_.window_title;
        const bool is_web = GuardEngine::is_web_target(atgt);

        D2D1_RECT_F info = D2D1::RectF(ml, cy, mr, cy + 52.0f);
        draw_glass_well(info, false, 10.0f);
        const std::wstring tgt_title = to_wide(!appeal_event_.target_label.empty() ? appeal_event_.target_label : appeal_event_.app_exe);
        const std::wstring scope_note = is_web
            ? L"Approving allows only this exact page for the task (new pages re-check)."
            : (!appeal_event_.task_id.empty()
                ? (L"Approving adds " + to_wide(appeal_event_.app_exe) + L" to this task’s whitelist.")
                : L"Approving allows this app for the current focus session.");
        draw_text(tgt_title, D2D1::RectF(info.left + 12.0f, info.top + 6.0f, info.right - 12.0f, info.top + 26.0f), fmt_body_bold_.Get(), kTextPrimary);
        draw_text(scope_note, D2D1::RectF(info.left + 12.0f, info.top + 26.0f, info.right - 12.0f, info.bottom - 6.0f), fmt_small_.Get(), kTextMuted);
        cy += 62.0f;

        draw_text(L"Why is this needed for the current block?", D2D1::RectF(ml, cy, mr, cy + 18.0f), fmt_small_.Get(), kTextSecondary);
        cy += 22.0f;
        draw_text_input(D2D1::RectF(ml, cy, mr, cy + 36.0f), TextFieldId::AppealReason, in_appeal_reason_,
                        L"e.g. Watching MIT 8.01 lecture for Problem 2");
        cy += 44.0f;

        if (appeal_pending_) {
            draw_inline_message(D2D1::RectF(ml, cy, mr, cy + 34.0f), L"Evaluating appeal with Gemini 4 Hydrogen…", 3);
        } else if (!appeal_feedback_.empty()) {
            draw_inline_message(D2D1::RectF(ml, cy, mr, cy + 34.0f), appeal_feedback_, appeal_feedback_ok_ ? 3 : 2);
        }

        const bool can_submit = !appeal_pending_ && PlatformWin::to_utf8(in_appeal_reason_).size() >= 4;
        draw_footer_sep(m.bottom - 58.0f);
        draw_button(D2D1::RectF(mr - 224.0f, m.bottom - 46.0f, mr - 96.0f, m.bottom - 14.0f),
                    appeal_pending_ ? L"Checking…" : L"Submit Appeal", "ga_go", 1, [this]() { submit_guard_appeal(); }, can_submit);
        draw_button(D2D1::RectF(mr - 88.0f, m.bottom - 46.0f, mr, m.bottom - 14.0f), L"Cancel", "ga_cn", 0, [this]() { close_modal(); });
    }
}

} // namespace lucent::win
