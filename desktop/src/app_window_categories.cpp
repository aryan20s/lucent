// Statistics > Categories: every category rule with its daily limit in one searchable list, and what none of
// them covers.
// What is shown, its order and its totals come from lucent::categories, which Android draws too.

#include "app_window_internal.hpp"
#include "quota_meter_win.hpp"

#include "lucent/rule_match.hpp"

namespace lucent::win {

using namespace detail;
using namespace lucent::ui::theme;

namespace {

constexpr size_t kLooseShown = 3; // uncategorized entries before Show All

std::wstring W(const std::string& s) { return PlatformWin::to_wide(s); }

} // namespace

void AppWindow::refresh_category_usage() {
    if (!db_.is_open()) {
        category_usage_ = {};
    } else {
        const auto days = SqliteStore::compute_recent_day_buckets(now_epoch(), 7, settings_.daily_reset_hour);
        store_current_activity();
        category_usage_ = categories::usage(db_.list_window_totals(days), nullptr, category_rules_);
    }
    refresh_category_view();
    refresh_last_window();
}

void AppWindow::refresh_last_window() {
    const GuardTarget& t = last_target_;
    last_name_w_ = W(!t.domain.empty() ? t.domain : t.app_exe);
    last_rule_w_.clear();
    if (last_name_w_.empty()) return;
    auto used = service_used_sec_;
    const std::string today = sched_.day_bucket(now_epoch());
    for (auto& [id, sec] : used) sec += guard_engine_.open_span_extra_seconds(id, today);
    last_rule_w_ = W(categories::coverage(category_rules_, t, used));
}

std::wstring AppWindow::reset_time_label() const {
    return W(hhmm_of(settings_.daily_reset_hour * 60));
}

void AppWindow::refresh_category_view() {
    categories::Query q;
    q.text = PlatformWin::to_utf8(in_category_search_);
    q.bucket = category_bucket_ - 1;
    q.limited = category_limited_;
    q.sort = category_sort_;
    q.descending = category_descending_;
    category_view_ = categories::view(category_rules_, category_usage_, q);

    // Rendering reads finished text only: patterns are put in plain words here, once per change
    category_rows_.clear();
    category_rows_.reserve(category_view_.rows.size());
    for (const auto& r : category_view_.rows) {
        CategoryRowText t;
        t.name = W(r.rule.name);
        t.matches = W(rule_match::matches_summary(r.rule.rules));
        t.exclusions = W(rule_match::exclusions_summary(r.rule.rules));
        t.category = W(r.rule.category);
        t.time = r.seconds >= 60 ? format_duration_hm(r.seconds) : L"–";
        category_rows_.push_back(std::move(t));
    }
    request_redraw();
}

void AppWindow::show_category_rules() {
    in_category_search_.clear();
    category_bucket_ = 0;
    category_limited_ = false;
    refresh_category_view();
}

void AppWindow::categorize_activity(const categories::Uncategorized& item, int bucket) {
    CategoryRule r = categories::rule_for_activity(item.label, item.is_site, bucket);
    if (!rule_match::has_rules(r.rules)) return;
    r.id = SqliteStore::generate_id("cr");
    db_.upsert_category_rule(r);
    reclassify_and_refresh();
    undo_restore_ = [this, id = r.id]() { db_.delete_category_rule(id); reclassify_and_refresh(); };
    show_toast(W(r.name + " is now " + r.category), /*with_undo=*/true);
}

void AppWindow::delete_category_rule(const CategoryRule& rule) {
    delete_with_undo(W(rule.name) + L" deleted",
        [this, id = rule.id]() { db_.delete_category_rule(id); reclassify_and_refresh(); },
        [this, rule]() { db_.upsert_category_rule(rule); reclassify_and_refresh(); });
}

// A column title that sorts by its column; again to turn the order round.
void AppWindow::draw_sort_header(D2D1_RECT_F r, std::wstring_view label, categories::Sort key, const char* id, bool trailing) {
    const bool on = category_sort_ == key;
    const uint64_t hk = hash_cstr(id);
    const float tw = measure_text_w(label, fmt_small_.Get());
    const float x = trailing ? r.right - tw : r.left;
    const D2D1_COLOR_F col = lerp_col(on ? kTextPrimary : kTextMuted, kTextPrimary, hover_amount(hk));
    draw_text(label, D2D1::RectF(x, r.top, x + tw + 2.0f, r.bottom), fmt_small_.Get(), col);
    if (on) {
        // A chevron beside it; on the free side of a trailing column
        const float cx = trailing ? x - 10.0f : x + tw + 11.0f, cy = (r.top + r.bottom) * 0.5f, d = category_descending_ ? 1.7f : -1.7f;
        brush_->SetColor(col);
        dc_->DrawLine(D2D1::Point2F(cx - 3.5f, cy - d), D2D1::Point2F(cx, cy + d), brush_.Get(), 1.4f);
        dc_->DrawLine(D2D1::Point2F(cx, cy + d), D2D1::Point2F(cx + 3.5f, cy - d), brush_.Get(), 1.4f);
    }
    const D2D1_RECT_F hr = clip_hit_rect(D2D1::RectF(x - (trailing ? 18.0f : 6.0f), r.top, x + tw + (trailing ? 6.0f : 20.0f), r.bottom));
    if (hr.right <= hr.left) return;
    buttons_.push_back(HitButton{hr, hk, [this, key, on]() {
        category_descending_ = on ? !category_descending_ : key == categories::Sort::Usage;
        category_sort_ = key;
        refresh_category_view();
    }, true});
}

float AppWindow::draw_stats_categories(D2D1_RECT_F view, float y) {
    const float w = view.right - view.left;

    // Search
    constexpr float kSearchH = 34.0f;
    const bool searching = !in_category_search_.empty();
    draw_text_input(D2D1::RectF(view.left, y, searching ? view.right - kSearchH - kMediumSpacing : view.right, y + kSearchH),
                    TextFieldId::CategorySearch, in_category_search_, L"Search rules, apps, websites, or categories");
    if (searching) {
        draw_button(D2D1::RectF(view.right - kSearchH, y, view.right, y + kSearchH), L"×", "ct_clr", 0, [this]() {
            in_category_search_.clear();
            refresh_category_view();
        });
    }
    y += kSearchH + kLargeSpacing;

    // Filters: life bucket with counts on the left, limits on the right
    constexpr float kGap = 6.0f;
    const auto counted = [&](const wchar_t* label, size_t i) { return std::wstring(label) + L"  " + std::to_wstring(category_view_.counts[i]); };
    const std::wstring labels[5] = {counted(L"All", 0), counted(L"Work", 1), counted(L"Hobby", 2), counted(L"Fun", 3), counted(L"Drift", 4)};
    constexpr float kBucketsW = 58.0f + 74.0f + 78.0f + 62.0f + 66.0f + 4.0f * kGap;
    constexpr float kLimitedW = 118.0f;
    draw_segmented(D2D1::RectF(view.left, y, view.left + kBucketsW, y + kRowButtonH), {labels[0], labels[1], labels[2], labels[3], labels[4]},
                   category_bucket_, "ct_b", [this](int i) { category_bucket_ = i; refresh_category_view(); },
                   kGap, {58.0f, 74.0f, 78.0f, 62.0f, 66.0f});
    const bool wrap = w < kBucketsW + kLimitedW + kLargeSpacing;
    if (wrap) y += kRowButtonH + kMediumSpacing;
    const float sl = wrap ? view.left : view.right - kLimitedW;
    draw_button(D2D1::RectF(sl, y, sl + kLimitedW, y + kRowButtonH), L"With a limit  " + std::to_wstring(category_view_.limited),
                "ct_lim", category_limited_ ? 5 : 0, [this]() { category_limited_ = !category_limited_; refresh_category_view(); });
    y += kRowButtonH + kLargeSpacing;

    // The last window used, and the rule it falls under
    if (!last_rule_w_.empty() && !searching && category_bucket_ == 0) {
        const float a = measure_text_w(L"Last used", fmt_small_.Get()) + kLargeSpacing;
        const float b = std::min(measure_text_w(last_name_w_, fmt_small_.Get()) + 6.0f, w * 0.4f);
        draw_text(L"Last used", D2D1::RectF(view.left, y, view.left + a, y + 18.0f), fmt_small_.Get(), kAccentCyan);
        draw_text(last_name_w_, D2D1::RectF(view.left + a, y, view.left + a + b, y + 18.0f), fmt_small_.Get(), kTextPrimary);
        draw_text(last_rule_w_, D2D1::RectF(view.left + a + b, y, view.right, y + 18.0f), fmt_small_.Get(), kTextMuted);
        y += 18.0f + kLargeSpacing;
    }
    y += kSectionSpacing - kLargeSpacing;

    // What no rule covers: one click puts it in a bucket
    const auto& loose = category_view_.uncategorized;
    if (!loose.empty()) {
        const size_t n = category_loose_open_ ? loose.size() : std::min(kLooseShown, loose.size());
        const bool more = loose.size() > kLooseShown;
        const D2D1_RECT_F card = D2D1::RectF(view.left, y, view.right,
            y + list_card_height(n, kRowH) + (more ? kRowButtonH + kMediumSpacing : 0.0f));
        draw_glass_card(card);
        const float l = card.left + kCardPadding, r = card.right - kCardPadding;
        draw_text(L"Not Categorized Yet", card_title_band(card, l, l + 190.0f), fmt_h2_.Get(), kTextSecondary);
        draw_text(format_duration_hm(category_view_.uncategorized_seconds) + L" in the last 7 days",
                  card_title_band(card, l + 190.0f, r), fmt_small_right_.Get(), kTextMuted);
        float ry = card.top + kCardHeaderH;
        constexpr const wchar_t* kNames[4] = {L"Work", L"Hobby", L"Fun", L"Drift"};
        constexpr float kWidths[4] = {54.0f, 60.0f, 48.0f, 52.0f};
        const D2D1_COLOR_F cols[4] = {kBucketWork, kBucketHobby, kBucketFun, kBucketDrift};
        for (size_t i = 0; i < n; ++i) {
            const D2D1_RECT_F row = D2D1::RectF(l, ry, r, ry + kRowH);
            draw_glass_well(row, false, kCornerRadius);
            float x = row.right - kMediumSpacing;
            for (int b = 3; b >= 0; --b) {
                const D2D1_RECT_F br = centered_in_row(row, x, kWidths[b], kRowButtonH);
                draw_button_dyn(br, L"", "ct_q" + std::to_string(b) + loose[i].label, 0,
                                [this, item = loose[i], b]() { categorize_activity(item, b); });
                draw_text(kNames[b], br, fmt_small_center_.Get(), cols[b]);
                x -= kWidths[b] + kRowBtnGap;
            }
            draw_text(format_duration_hm(loose[i].seconds), D2D1::RectF(x - 78.0f, row.top, x - 6.0f, row.bottom), fmt_mono_right_.Get(), kTextMuted);
            draw_text(W(loose[i].label), D2D1::RectF(row.left + kRowPadX, row.top, x - 86.0f, row.bottom), fmt_body_.Get(), kTextPrimary);
            ry += kRowH + kRowGap;
        }
        if (more) {
            const std::wstring label = category_loose_open_ ? L"Show Fewer" : L"Show All " + std::to_wstring(loose.size());
            draw_button(D2D1::RectF(l, ry, l + 112.0f, ry + kRowButtonH), label, "ct_more", 0,
                        [this]() { category_loose_open_ = !category_loose_open_; });
        }
        y = card.bottom + kSectionSpacing;
    }

    // The rules
    if (category_rows_.empty()) {
        const D2D1_RECT_F card = D2D1::RectF(view.left, y, view.right, y + 156.0f);
        draw_glass_card(card);
        if (category_rules_.empty()) {
            draw_placeholder_message(card, L"No category rules", L"Rules sort apps and websites into Work, Hobby, Fun, and Drift, and can limit them.",
                                     L"Add Rule…", "ct_emp", [this]() { open_modal(ModalKind::EditCategoryRule); });
        } else {
            draw_placeholder_message(card, L"No rules match", L"Try another word or filter.",
                                     L"Clear Search and Filters", "ct_emp", [this]() { show_category_rules(); });
        }
        return card.bottom + 8.0f;
    }

    constexpr float kHeadH = 36.0f, kExtraLine = 17.0f;
    float h = kHeadH;
    for (const auto& t : category_rows_) h += kRowTallH + (t.exclusions.empty() ? 0.0f : kExtraLine);
    const D2D1_RECT_F card = D2D1::RectF(view.left, y, view.right, y + h + 4.0f);
    draw_glass_card(card);
    const float l = card.left + kCardPadding, r = card.right - kCardPadding;
    // Right to left: Edit, the week's time, today's limit, the category; the rule takes the rest
    const float edit_l = r - 56.0f, time_l = edit_l - 96.0f, limit_l = time_l - std::clamp(w * 0.17f, 104.0f, 150.0f) - kLargeSpacing, cat_l = limit_l - 118.0f;
    const std::string today = sched_.day_bucket(now_epoch());
    const auto divider = [&](float at) {
        brush_->SetColor(kSidebarBorder);
        dc_->DrawLine(D2D1::Point2F(card.left + 1.0f, at), D2D1::Point2F(card.right - 1.0f, at), brush_.Get(), 1.0f);
    };
    draw_sort_header(D2D1::RectF(l, card.top, cat_l, card.top + kHeadH), L"Rule", categories::Sort::Name, "cs_n", false);
    draw_sort_header(D2D1::RectF(cat_l, card.top, limit_l, card.top + kHeadH), L"Category", categories::Sort::Category, "cs_c", false);
    draw_text(L"Limit today", D2D1::RectF(limit_l, card.top, time_l, card.top + kHeadH), fmt_small_.Get(), kTextMuted);
    draw_sort_header(D2D1::RectF(time_l, card.top, edit_l - kLargeSpacing, card.top + kHeadH), L"Last 7 days", categories::Sort::Usage, "cs_u", true);

    float ry = card.top + kHeadH;
    for (size_t i = 0; i < category_rows_.size() && i < category_view_.rows.size(); ++i) {
        const CategoryRowText& t = category_rows_[i];
        const CategoryRule& rule = category_view_.rows[i].rule;
        const D2D1_RECT_F row = D2D1::RectF(l, ry, r, ry + kRowTallH + (t.exclusions.empty() ? 0.0f : kExtraLine));
        divider(ry);

        const float tr = cat_l - kLargeSpacing;
        draw_text(t.name, D2D1::RectF(l, ry + 7.0f, tr, ry + 27.0f), fmt_body_.Get(), kTextPrimary);
        draw_text(t.matches, D2D1::RectF(l, ry + 27.0f, tr, ry + 45.0f), fmt_small_.Get(), kTextMuted);
        if (!t.exclusions.empty()) draw_text(t.exclusions, D2D1::RectF(l, ry + 44.0f, tr, ry + 62.0f), fmt_small_.Get(), kTextMuted);

        const D2D1_COLOR_F col = category_color(rule.category, rule.bucket, false);
        const float pill_w = std::min(measure_text_w(t.category, fmt_small_.Get()) + 24.0f, 110.0f);
        draw_pill(centered_in_row(row, cat_l + pill_w, pill_w, kPillH), t.category, D2D1_COLOR_F{col.r, col.g, col.b, 0.16f}, col);
        if (rule.has_limit()) {
            const auto it = service_used_sec_.find(rule.id);
            const int64_t used = (it != service_used_sec_.end() ? it->second : 0) + guard_engine_.open_span_extra_seconds(rule.id, today);
            const bool over = used >= rule.daily_limit_sec;
            const float mid = (row.top + row.bottom) * 0.5f, lr = time_l - kLargeSpacing;
            wchar_t use[40]{};
            if (rule.daily_limit_sec == 0) wcscpy_s(use, L"Blocked");
            else std::swprintf(use, 40, L"%d / %d min", static_cast<int>(used / 60), rule.daily_limit_sec / 60);
            draw_text(use, D2D1::RectF(limit_l, mid - 17.0f, lr, mid + 1.0f), fmt_mono_.Get(), over ? kAccentPink : kAccentMint);
            draw_quota_meter(dc_.Get(), brush_.Get(), D2D1::RectF(limit_l, mid + 6.0f, lr, mid + 12.0f), used, rule.daily_limit_sec,
                             rule.daily_limit_sec == 0 ? 0 : rule.checkin_every_sec, over ? kAccentPink : kAccentMint);
        } else {
            draw_text(L"No limit", D2D1::RectF(limit_l, row.top, time_l, row.bottom), fmt_small_.Get(), kTextMuted);
        }
        draw_text(t.time, D2D1::RectF(time_l, row.top, edit_l - kLargeSpacing, row.bottom), fmt_mono_right_.Get(), kTextSecondary);
        draw_button_dyn(centered_in_row(row, r, 56.0f, kRowButtonH), L"Edit…", "ct_e" + rule.id, 0,
                        [this, copy = rule]() { open_edit_category_rule(copy); });
        ry = row.bottom;
    }
    return card.bottom + 8.0f;
}

} // namespace lucent::win
