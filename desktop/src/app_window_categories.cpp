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
    last_name_w_ = W(!t.domain.empty() ? t.domain : rule_match::activity_app(t));
    last_rule_w_.clear();
    if (last_name_w_.empty()) return;
    auto used = service_used_sec_;
    const std::string today = sched_.day_bucket(now_epoch());
    for (auto& [id, sec] : used) sec += guard_engine_.open_span_extra_seconds(id, today);
    last_rule_w_ = W(categories::coverage(rules_in_force(), t, used));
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
        if (std::string except = rule_match::exclusions_summary(r.rule.rules); !except.empty()) {
            except[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(except[0])));
            t.matches += L", " + W(except);
        }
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
    if (const categories::Clash c = categories::clash(category_rules_, r.rules, {}, {}); c.rule) {
        return show_toast(L"“" + W(c.rule->name) + L"” already matches " + W(c.what) + L". Edit that rule instead.");
    }
    r.id = SqliteStore::generate_id("cr");
    db_.upsert_category_rule(r);
    reclassify_and_refresh();
    undo_restore_ = [this, id = r.id]() { db_.delete_category_rule(id); reclassify_and_refresh(); };
    show_toast(W(r.name + " is now " + r.category), /*with_undo=*/true);
}

void AppWindow::load_rules() {
    category_rules_ = db_.list_category_rules();
    rule_changes_ = db_.list_rule_changes();
    load_count_idle();
    load_terminals();
    clash_key_.clear();
}

bool AppWindow::has_limits() const {
    return std::any_of(category_rules_.begin(), category_rules_.end(), [](const CategoryRule& r) { return r.has_limit(); });
}

void AppWindow::load_count_idle() {
    count_idle_ = db_.load_count_idle();
    count_idle_names_ = W(categories::short_list(count_idle_.edited()));
}

void AppWindow::set_count_idle(const categories::CountIdle& list) {
    db_.save_count_idle(list);
    load_count_idle();
}

void AppWindow::load_terminals() {
    terminals_ = terminals::from_text(db_.load_app_state("terminals"));
    activity_watcher_.set_terminals(terminals_.now);
    MatchRules names;
    names.exe = terminals_.edited().terminals;
    terminal_names_ = W(categories::short_list(names));
}

void AppWindow::set_terminals(const terminals::Config& c) {
    db_.save_app_state("terminals", terminals::to_text(c));
    load_terminals();
}

const categories::RuleChange* AppWindow::waiting_change(const std::string& rule_id) const {
    const auto it = std::find_if(rule_changes_.begin(), rule_changes_.end(), [&](const categories::RuleChange& c) { return c.to.id == rule_id; });
    return rule_id.empty() || it == rule_changes_.end() ? nullptr : &*it;
}

std::wstring AppWindow::starts_label(int64_t due_s) const {
    const int64_t day = local_day_of(due_s);
    return W(std::string(weekday_short(weekday_of(day))) + " " + hhmm_of(static_cast<int>((due_s - local_epoch_at(day, 0)) / 60)));
}

void AppWindow::save_category_rule(const CategoryRule& edited) {
    const auto old = std::find_if(category_rules_.begin(), category_rules_.end(), [&](const CategoryRule& r) { return r.id == edited.id; });
    categories::RuleEdit e = categories::split_edit(old == category_rules_.end() ? nullptr : &*old, edited, now_epoch(), settings_.daily_reset_hour);
    const categories::RuleChange* before = waiting_change(edited.id);
    // Saved again as it was: it does not start waiting anew
    if (e.later && before && !before->remove && categories::same_rule(before->to, e.later->to)) e.later->due_s = before->due_s;
    if (e.later) db_.set_rule_change(*e.later);
    else db_.clear_rule_change(edited.id);
    db_.upsert_category_rule(e.now);
    reclassify_and_refresh();
    if (e.later) show_toast(L"Looser, so it starts " + starts_label(e.later->due_s));
}

void AppWindow::cancel_rule_change(const std::string& rule_id) {
    db_.clear_rule_change(rule_id);
    load_rules();
    refresh_category_view();
}

void AppWindow::apply_waiting_changes(int64_t now_s) {
    if (std::any_of(rule_changes_.begin(), rule_changes_.end(), [&](const categories::RuleChange& c) { return c.due_s <= now_s; })) {
        db_.apply_rule_changes(now_s);
        reclassify_and_refresh();
    }
    if (count_idle_.due_s > 0 && count_idle_.due_s <= now_s) set_count_idle({count_idle_.later, {}, 0});
    if (terminals_.due_s > 0 && terminals_.due_s <= now_s) set_terminals({terminals_.later, {}, 0});
    if (session_is_strict(sched_.guarded())) return; // a strict block goes first
    const auto due = [&](int64_t AppSettings::* at) {
        return settings_.*at > 0 && settings_.*at <= now_s && std::exchange(settings_.*at, 0) > 0;
    };
    if (due(&AppSettings::tracking_off_at) && settings_.activity_tracking_enabled) set_activity_tracking(false);
    if (due(&AppSettings::guard_off_at)) {
        settings_.guard_enforcement_enabled = false;
        guard_overlay_.dismiss();
        audio_muter_.unmute_all();
        persist_settings();
    }
    if (due(&AppSettings::reopen_off_at)) {
        settings_.reopen_when_closed = false;
        watcher_.stop();
        persist_settings();
    }
}

bool AppWindow::wait_to_turn_off(int64_t AppSettings::* due) {
    if (settings_.*due > 0) { // the second time takes it back
        settings_.*due = 0;
        persist_settings();
        return true;
    }
    if (!has_limits()) return false;
    settings_.*due = categories::looser_from(now_epoch(), settings_.daily_reset_hour);
    persist_settings();
    show_toast(L"Your limits need this, so it turns off " + starts_label(settings_.*due));
    return true;
}

void AppWindow::delete_category_rule(const CategoryRule& rule) {
    const int64_t now_s = now_epoch();
    if (categories::deletes_later(rule, now_s)) {
        categories::RuleChange gone{rule, true, categories::looser_from(now_s, settings_.daily_reset_hour)};
        db_.set_rule_change(gone);
        load_rules();
        refresh_category_view();
        undo_restore_ = [this, id = rule.id]() { cancel_rule_change(id); };
        show_toast(W(rule.name) + L" has a limit, so it is deleted " + starts_label(gone.due_s), /*with_undo=*/true);
        return;
    }
    db_.clear_rule_change(rule.id);
    delete_with_undo(W(rule.name) + L" deleted",
        [this, id = rule.id]() { db_.delete_category_rule(id); reclassify_and_refresh(); },
        [this, rule]() { db_.upsert_category_rule(rule); reclassify_and_refresh(); });
}

// A column title that sorts by its column; again to turn the order round.
void AppWindow::draw_sort_header(float l, float mid, float r, std::wstring_view label, categories::Sort key, const char* id, bool trailing) {
    const bool on = category_sort_ == key;
    const uint64_t hk = hash_cstr(id);
    IDWriteTextFormat* fmt = (on ? fmt_label_ : fmt_small_).Get();
    const std::wstring text = std::wstring(label) + (!on ? L"" : category_descending_ ? L" ▾" : L" ▴");
    const float tw = std::ceil(measure_text_w(text, fmt)) + 2.0f, x = trailing ? r - tw : l;
    draw_mid(text, x, mid, x + tw, fmt, lerp_col(on ? kTextPrimary : kTextSecondary, kTextPrimary, hover_amount(hk)));
    const D2D1_RECT_F hr = clip_hit_rect(D2D1::RectF(x - 6.0f, mid - 16.0f, x + tw + 6.0f, mid + 16.0f));
    if (hr.right <= hr.left) return;
    buttons_.push_back(HitButton{hr, hk, [this, key, on]() {
        category_descending_ = on ? !category_descending_ : key == categories::Sort::Usage;
        category_sort_ = key;
        refresh_category_view();
    }, true});
}

float AppWindow::draw_stats_categories(D2D1_RECT_F view, float y) {
    const float w = view.right - view.left;

    // Search, then the filters beside it, or below it when there is no room
    const bool searching = !in_category_search_.empty();
    std::wstring labels[5];
    constexpr const wchar_t* kBuckets[5] = {L"All ", L"Work ", L"Hobby ", L"Fun ", L"Drift "};
    for (size_t i = 0; i < 5; ++i) labels[i] = kBuckets[i] + std::to_wstring(category_view_.counts[i]);
    const std::wstring_view views[5] = {labels[0], labels[1], labels[2], labels[3], labels[4]};
    const std::wstring limited = L"With a limit " + std::to_wstring(category_view_.limited);
    const float sw = segmented_w(views), lw = button_w(limited);
    const bool beside = w >= sw + lw + kGapTight * 2.0f + 300.0f;
    const float search_r = beside ? view.right - sw - lw - kGapTight * 2.0f : view.right;
    field_on_map_ = true;
    draw_text_input(D2D1::RectF(view.left, y, search_r, y + kButtonH), TextFieldId::CategorySearch, in_category_search_, L"Search rules, apps, websites, or categories", searching ? kButtonH : 0.0f);
    field_on_map_ = false;
    if (searching) {
        draw_remove(search_r - 12.0f, y + kButtonH * 0.5f, "ct_clr", [this]() {
            in_category_search_.clear();
            refresh_category_view();
        });
    }
    if (!beside) y += kButtonH + kGapItem;
    const float fl = beside ? search_r + kGapTight : view.left;
    draw_segmented(D2D1::RectF(fl, y, fl + sw, y + kButtonH), std::span<const std::wstring_view>(views), category_bucket_, "ct_b", [this](int i) { category_bucket_ = i; refresh_category_view(); });
    draw_button(D2D1::RectF(fl + sw + kGapTight, y, fl + sw + kGapTight + lw, y + kButtonH), limited, "ct_lim", category_limited_ ? kBtnOn : kBtn, [this]() {
        category_limited_ = !category_limited_;
        refresh_category_view();
    });
    y += kButtonH + kGapCard;

    // The last window used, and the rule it falls under
    if (!last_rule_w_.empty() && !searching && category_bucket_ == 0) {
        const std::wstring last = L"Last used: " + last_name_w_ + L", " + last_rule_w_;
        clear_map(view.left, y + kCap13 * 0.5f, std::min(view.right - view.left, measure_text_w(last, fmt_small_.Get())));
        y = draw_cap(last, view.left, y, view.right, fmt_small_.Get(), kTextSecondary) + kGapCard;
    }
    if (!category_view_.uncategorized.empty()) y = draw_uncategorized_card(view, y) + kGapCard;

    if (category_rows_.empty()) {
        const float pad = card_pad(w);
        const D2D1_RECT_F card = D2D1::RectF(view.left, y, view.right, y + pad * 2.0f + kEmptyH);
        draw_card(card);
        if (category_rules_.empty()) {
            draw_empty(card.left + pad, card.top + pad, card.right - pad, L"No category rules", L"Rules sort apps and websites into Work, Hobby, Fun, and Drift, and can limit them.",
                       L"Add Rule…", "ct_emp", [this]() { open_modal(ModalKind::EditCategoryRule); });
        } else {
            draw_empty(card.left + pad, card.top + pad, card.right - pad, L"No rules match", L"Try another word or filter.", L"Clear Search and Filters", "ct_emp", [this]() { show_category_rules(); });
        }
        return card.bottom;
    }
    return draw_rules_table(view, y);
}

// What no rule covers: one click puts it in a bucket.
float AppWindow::draw_uncategorized_card(D2D1_RECT_F view, float y) {
    constexpr float kTrim = (kRowH - kRowBtnH) * 0.5f;
    constexpr const wchar_t* kNames[4] = {L"Work", L"Hobby", L"Fun", L"Drift"};
    const auto& loose = category_view_.uncategorized;
    const size_t n = category_loose_open_ ? loose.size() : std::min(kLooseShown, loose.size());
    const bool more = loose.size() > kLooseShown;
    const float pad = card_pad(view.right - view.left), l = view.left + pad, r = view.right - pad;
    const D2D1_RECT_F card = D2D1::RectF(view.left, y, view.right, y + pad * 2.0f + kCap18 + kGapPart + static_cast<float>(n) * kRowH - kTrim * 2.0f + (more ? kGapCard + kButtonH : 0.0f));
    draw_card(card);
    y = draw_cap(L"Not Categorized Yet", l, y + pad, r, fmt_h2_.Get(), kTextPrimary);
    draw_cap(format_duration_hm(category_view_.uncategorized_seconds) + L" in the last 7 days", l + 190.0f, y - kCap13, r, fmt_small_right_.Get(), kTextSecondary);
    y += kGapPart - kTrim;
    float widths[4]{}, all = 0.0f;
    for (int b = 0; b < 4; ++b) all += widths[b] = button_w(kNames[b]);
    for (size_t i = 0; i < n; ++i) {
        const float mid = y + kRowH * 0.5f;
        if (i > 0) draw_line(l, r, y);
        float x = r - all;
        fill_rrect(D2D1::RectF(x, mid - kRowBtnH * 0.5f, r, mid + kRowBtnH * 0.5f), kCtlRadius, kSegTrack);
        for (int b = 0; b < 4; ++b) {
            draw_button_dyn(D2D1::RectF(x, mid - kRowBtnH * 0.5f, x + widths[b], mid + kRowBtnH * 0.5f), kNames[b], "ct_q" + std::to_string(b) + loose[i].label, kBtnQuiet,
                            [this, item = loose[i], b]() { categorize_activity(item, b); });
            x += widths[b];
        }
        draw_mid(format_duration_hm(loose[i].seconds), r - all - 96.0f, mid, r - all - 16.0f, fmt_body_right_.Get(), kTextSecondary);
        draw_mid(W(loose[i].label), l, mid, r - all - 100.0f, fmt_body_.Get(), kTextPrimary);
        y += kRowH;
    }
    if (more) {
        const std::wstring label = category_loose_open_ ? L"Show Fewer" : L"Show All " + std::to_wstring(loose.size());
        draw_button(D2D1::RectF(l, card.bottom - pad - kButtonH, l + button_w(label), card.bottom - pad), label, "ct_more", kBtn, [this]() { category_loose_open_ = !category_loose_open_; });
    }
    return card.bottom;
}

float AppWindow::draw_rules_table(D2D1_RECT_F view, float y) {
    constexpr float kHeadH = 48.0f, kEditW = 62.0f;
    const float w = view.right - view.left, pad = card_pad(w), l = view.left + pad, r = view.right - pad;
    const D2D1_RECT_F card = D2D1::RectF(view.left, y, view.right, y + kHeadH + kRowTwoH * static_cast<float>(category_rows_.size()));
    draw_card(card);
    // Right to left: Edit, the week's time, today's limit, the category; the rule takes the rest
    const bool wide = w >= 900.0f;
    const float time_r = r - kEditW - (wide ? w * 0.04f : 16.0f), limit_l = time_r - (wide ? w * 0.28f : 200.0f), cat_l = limit_l - (wide ? w * 0.16f : 140.0f);
    const float head = y + kHeadH * 0.5f;
    draw_sort_header(l, head, cat_l, L"Rule", categories::Sort::Name, "cs_n", false);
    draw_sort_header(cat_l, head, limit_l, L"Category", categories::Sort::Category, "cs_c", false);
    draw_mid(L"Limit today", limit_l, head, time_r, fmt_small_.Get(), kTextSecondary);
    draw_sort_header(limit_l, head, time_r, L"Last 7 days", categories::Sort::Usage, "cs_u", true);
    y += kHeadH;
    const std::string today = sched_.day_bucket(now_epoch());
    for (size_t i = 0; i < category_rows_.size() && i < category_view_.rows.size(); ++i) {
        const CategoryRowText& t = category_rows_[i];
        const CategoryRule& rule = category_view_.rows[i].rule;
        const float mid = y + kRowTwoH * 0.5f;
        draw_line(card.left, card.right, y);
        draw_two_lines(l, mid, cat_l - kGapItem, t.name, {}, kTextSecondary, t.matches);
        // The limit, and under it what it changes to
        float lim = mid;
        if (const categories::RuleChange* c = waiting_change(rule.id)) {
            const std::wstring to = c->remove ? L"deleted" : !c->to.has_limit() ? L"no limit"
                : c->to.daily_limit_sec != rule.daily_limit_sec ? std::to_wstring(c->to.daily_limit_sec / 60) + L" min" : L"changed";
            lim = mid - (kTwoLines - kCap14) * 0.5f;
            draw_cap(starts_label(c->due_s) + L": " + to, limit_l, mid + kTwoLines * 0.5f - kCap12, time_r - 80.0f, fmt_fine_.Get(), kTextSecondary);
        }
        draw_dot(cat_l, mid, category_color(rule.category, rule.bucket, false));
        draw_mid(t.category, cat_l + 20.0f, mid, limit_l - kGapTight, fmt_body_.Get(), kTextPrimary);
        if (settings_.off_duty && rule.allow_off_duty && rule.has_limit()) {
            draw_mid(L"Off until " + reset_time_label(), limit_l, lim, limit_l + 112.0f, fmt_body_.Get(), kAccent);
        } else if (rule.has_limit()) {
            const auto it = service_used_sec_.find(rule.id);
            const int64_t used = (it != service_used_sec_.end() ? it->second : 0) + guard_engine_.open_span_extra_seconds(rule.id, today);
            const bool over = used >= rule.daily_limit_sec;
            draw_mid(rule.daily_limit_sec == 0 ? std::wstring(L"Always blocked") : std::to_wstring(used / 60) + L" of " + std::to_wstring(rule.daily_limit_sec / 60) + L" min",
                     limit_l, lim, limit_l + 112.0f, fmt_body_.Get(), over ? kAccentPink : kTextPrimary);
            if (!over && wide) draw_quota_meter(dc_.Get(), brush_.Get(), D2D1::RectF(limit_l + 114.0f, lim - 3.0f, limit_l + 186.0f, lim + 3.0f), used, rule.daily_limit_sec, rule.checkin_every_sec, kAccent);
        } else {
            draw_mid(L"No limit", limit_l, mid, limit_l + 112.0f, fmt_body_.Get(), kTextMuted);
        }
        draw_mid(t.time, time_r - 90.0f, mid, time_r, fmt_body_right_.Get(), kTextPrimary);
        draw_button_dyn(D2D1::RectF(r - kEditW, mid - kRowTwoBtnH * 0.5f, r, mid + kRowTwoBtnH * 0.5f), L"Edit…", "ct_e" + rule.id, kBtn, [this, copy = rule]() { open_edit_category_rule(copy); });
        y += kRowTwoH;
    }
    return card.bottom;
}

} // namespace lucent::win
