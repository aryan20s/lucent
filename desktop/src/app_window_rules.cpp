#include "app_window_internal.hpp"
#include "lucent/text_util.hpp"

#include <cstring>

// The match-rules editor shared by the rule dialog and the block composer:
// one row per kind of rule, each with a match field and an "except" field, plus the recent-apps
// list that app fields offer while they are typed in.

namespace lucent::win {

using namespace lucent::ui::theme;
using namespace lucent::win::detail;

namespace {

// Rule fields are consecutive in TextFieldId: match and except of each kind, in dialog order.
constexpr int kFirstRuleField = static_cast<int>(TextFieldId::RuleExe);

constexpr TextFieldId rule_field(int kind, bool exclude) noexcept {
    return static_cast<TextFieldId>(kFirstRuleField + kind * 2 + (exclude ? 1 : 0));
}

struct RuleKindRow {
    MatchKind kind;
    const wchar_t* label;
    const wchar_t* allowed_label; // in a block's whitelist
    const wchar_t* menu_label;
    const wchar_t* placeholder;
    const char* remove_id;
};
constexpr RuleKindRow kRuleKinds[4] = {
    {MatchKind::Exe, L"Windows apps", L"Allowed Windows apps", L"Windows Apps", L"WhatsApp.Root.exe, Discord.exe", "mr_x0"},
    {MatchKind::Title, L"Window titles", L"Allowed window titles", L"Window Titles", L"Regex, such as WhatsApp", "mr_x1"},
    {MatchKind::Url, L"Website URLs", L"Allowed website URLs", L"Website URLs", L"Regex, such as ^https://web\\.whatsapp\\.com/", "mr_x2"},
    {MatchKind::Package, L"Android packages", L"Allowed Android packages", L"Android Packages", L"Regex, such as ^com\\.whatsapp$", "mr_x3"},
};

int kind_index(MatchKind k) noexcept {
    for (int i = 0; i < 4; ++i) if (kRuleKinds[i].kind == k) return i;
    return -1;
}

std::string MatchRules::* const kRuleMembers[8] = {
    &MatchRules::exe, &MatchRules::not_exe, &MatchRules::title, &MatchRules::not_title,
    &MatchRules::url, &MatchRules::not_url, &MatchRules::package, &MatchRules::not_package};

constexpr int kFirstSetField = static_cast<int>(TextFieldId::RuleSet0);
constexpr int kSetParts = 4;
struct SetPart {
    MatchKind kind;
    const wchar_t* word;
    std::string MatchAll::* member;
};
constexpr SetPart kSetPartsOf[kSetParts] = {
    {MatchKind::Exe, L"app", &MatchAll::exe}, {MatchKind::Title, L"title", &MatchAll::title},
    {MatchKind::Url, L"URL", &MatchAll::url}, {MatchKind::Package, L"package", &MatchAll::package}};

constexpr TextFieldId set_field(size_t set, int part) noexcept { return static_cast<TextFieldId>(kFirstSetField + static_cast<int>(set) * kSetParts + part); }
// The combination a field is in, or -1.
int set_of(TextFieldId id) noexcept {
    const int i = static_cast<int>(id) - kFirstSetField;
    return i >= 0 && i < static_cast<int>(rule_match::kMaxAll) * kSetParts ? i / kSetParts : -1;
}
bool is_terminal_field(TextFieldId id) noexcept { return id == TextFieldId::TerminalApps || id == TextFieldId::TerminalShells; }

bool is_blank(const std::array<std::wstring, 4>& set) {
    return std::all_of(set.begin(), set.end(), [](const std::wstring& s) { return s.find_first_not_of(L" \t") == std::wstring::npos; });
}

constexpr int kSuggestRows = 7;
constexpr float kSuggestRowH = 32.0f;

// What is being typed: the entry the cursor is in, between commas.
std::pair<size_t, size_t> entry_at(const std::wstring& list, size_t caret) {
    caret = std::min(caret, list.size());
    const size_t before = caret == 0 ? std::wstring::npos : list.rfind(L',', caret - 1);
    const size_t after = list.find(L',', caret);
    return {before == std::wstring::npos ? 0 : before + 1, after == std::wstring::npos ? list.size() : after};
}

} // namespace

bool AppWindow::is_rule_field(TextFieldId id) noexcept {
    const int i = static_cast<int>(id) - kFirstRuleField;
    return (i >= 0 && i < 8) || set_of(id) >= 0 || is_terminal_field(id);
}

std::wstring* AppWindow::rule_field_buffer(TextFieldId id) {
    if (is_terminal_field(id)) return &in_terminals_[id == TextFieldId::TerminalApps ? 0 : 1];
    if (const int set = set_of(id); set >= 0) {
        const size_t part = static_cast<size_t>((static_cast<int>(id) - kFirstSetField) % kSetParts);
        return static_cast<size_t>(set) < in_rule_sets_.size() ? &in_rule_sets_[static_cast<size_t>(set)][part] : nullptr;
    }
    return is_rule_field(id) ? &in_rules_[static_cast<size_t>(static_cast<int>(id) - kFirstRuleField)] : nullptr;
}

void AppWindow::set_rule_fields(const MatchRules& r) {
    rule_rows_ = 0;
    for (size_t i = 0; i < 8; ++i) {
        in_rules_[i] = to_wide(r.*kRuleMembers[i]);
        if (!in_rules_[i].empty()) rule_rows_ = static_cast<uint8_t>(rule_rows_ | (1u << (i / 2)));
    }
    in_rule_sets_.clear();
    for (const MatchAll& c : r.all) {
        if (in_rule_sets_.size() < rule_match::kMaxAll) in_rule_sets_.push_back({to_wide(c.exe), to_wide(c.title), to_wide(c.url), to_wide(c.package)});
    }
    if (rule_rows_ == 0 && in_rule_sets_.empty()) rule_rows_ = 0b0001; // nothing yet: start with the Windows apps row
    rules_key_.clear();
}

MatchRules AppWindow::rule_fields() const {
    MatchRules r;
    for (size_t i = 0; i < 8; ++i) {
        if (rule_rows_ & (1u << (i / 2))) r.*kRuleMembers[i] = PlatformWin::to_utf8(in_rules_[i]);
    }
    for (const auto& set : in_rule_sets_) {
        MatchAll c;
        for (size_t i = 0; i < kSetParts; ++i) c.*kSetPartsOf[i].member = PlatformWin::to_utf8(set[i]);
        r.all.push_back(std::move(c));
    }
    return rule_match::tidy(r);
}

std::vector<TextFieldId> AppWindow::shown_rule_fields() const {
    std::vector<TextFieldId> out;
    for (int k = 0; k < 4; ++k) {
        if (!(rule_rows_ & (1u << k))) continue;
        out.push_back(rule_field(k, false));
        out.push_back(rule_field(k, true));
    }
    for (size_t i = 0; i < in_rule_sets_.size(); ++i) {
        for (int part = 0; part < (in_rule_sets_[i][3].empty() ? 3 : 4); ++part) out.push_back(set_field(i, part));
    }
    return out;
}

RulesProblem AppWindow::rule_fields_problem(TextFieldId* field) const {
    const MatchRules r = rule_fields();
    if (modal_ == ModalKind::CountIdle && !rule_match::has_rules(r) && !rule_match::has_exclusions(r)) return {}; // an empty list
    RulesProblem p = modal_ == ModalKind::NewBlock ? rule_match::allowed_problem(r) : rule_match::problem(r);
    if (p.message.empty() && modal_ == ModalKind::EditCategoryRule) {
        // Two rules for one thing would leave it to their order which limit counts. Asked every frame, worked out once.
        std::string key = editing_id_;
        for (const auto member : kRuleMembers) key += '\x1F' + r.*member;
        key += '\x1F' + rule_match::all_to_text(r.all);
        if (key != clash_key_) {
            clash_key_ = key;
            const categories::Clash c = categories::clash(category_rules_, r, editing_id_, rule_windows_);
            clash_problem_ = c.rule ? RulesProblem{c.kind, false, "\xE2\x80\x9C" + c.rule->name + "\xE2\x80\x9D already matches " + c.what + ". Edit that rule, or take it out there first."}
                                    : RulesProblem{};
        }
        p = clash_problem_;
    }
    // Empty combinations are left out of `r`: back to the one on the screen
    for (int i = 0; p.set >= 0 && i <= p.set && i < static_cast<int>(in_rule_sets_.size()); ++i) if (is_blank(in_rule_sets_[static_cast<size_t>(i)])) ++p.set;
    if (field && !p.message.empty() && p.set >= 0) {
        *field = set_field(static_cast<size_t>(p.set), kind_index(p.field));
    } else if (field && !p.message.empty()) {
        const int k = kind_index(p.field);
        const auto shown = shown_rule_fields();
        *field = k >= 0 ? rule_field(k, p.exclude) : (shown.empty() ? TextFieldId::None : shown.front());
    }
    return p;
}

// Activity is read once per dialog, never while drawing.
void AppWindow::load_rule_activity() {
    if (rule_activity_loaded_) return;
    rule_activity_loaded_ = true;
    store_current_activity();
    rule_windows_ = rule_match::window_times(db_.list_window_totals(
        SqliteStore::compute_recent_day_buckets(now_epoch(), 7, settings_.daily_reset_hour)));
    clash_key_.clear();
    rule_apps_.clear();
    for (auto& a : rule_match::recent_apps(rule_windows_)) {
        const std::string lo = text::to_lower_ascii(a.app);
        // The field takes exe names; Android packages from imported history have none
        if (lo.size() > 4 && lo.compare(lo.size() - 4, 4, ".exe") == 0) rule_apps_.push_back(std::move(a));
    }
    rules_key_.clear();
}

void AppWindow::refresh_rules_state() {
    std::string key(1, static_cast<char>('0' + static_cast<int>(modal_)));
    for (size_t i = 0; i < 8; ++i) {
        key += '\x1F';
        if (rule_rows_ & (1u << (i / 2))) key += PlatformWin::to_utf8(in_rules_[i]);
    }
    for (const auto& set : in_rule_sets_) for (const auto& s : set) key += '\x1E' + PlatformWin::to_utf8(s);
    if (key == rules_key_) return;
    rules_key_ = key;
    rules_problem_ = rule_fields_problem();
    rules_preview_ = ((modal_ == ModalKind::EditCategoryRule || modal_ == ModalKind::CountIdle) && rules_problem_.message.empty())
        ? rule_match::preview(rule_fields(), modal_ == ModalKind::EditCategoryRule ? categories::left_to(category_rules_, rule_fields(), editing_id_, rule_windows_) : rule_windows_, 4) : MatchPreview{};
}

// One field per kind of match, each with its exceptions. Returns the bottom of the last.
float AppWindow::draw_rules_editor(float l, float y, float r) {
    refresh_rules_state();
    const bool whitelist = modal_ == ModalKind::NewBlock;
    // An app name still being typed, with suggestions showing, is not told off yet
    const bool typing_app = suggest_.open && suggest_.typing && !app_suggestions().empty();
    const std::wstring problem = to_wide(rules_problem_.message);
    constexpr float kExceptW = 60.0f;
    bool first = true;
    for (int k = 0; k < 4; ++k) {
        if (!(rule_rows_ & (1u << k))) continue;
        const RuleKindRow& row = kRuleKinds[k];
        if (!first) y += kGapCard;
        first = false;
        draw_remove(r, y + kCap13 * 0.5f, row.remove_id, [this, k]() {
            rule_rows_ = static_cast<uint8_t>(rule_rows_ & ~(1u << k));
            in_rules_[static_cast<size_t>(k * 2)].clear();
            in_rules_[static_cast<size_t>(k * 2 + 1)].clear();
            close_app_suggestions();
        });
        y = form_label(l, y, r - 28.0f, whitelist ? row.allowed_label : row.label);
        const float fh = rule_field_height(rule_field(k, false), r - l, kButtonH);
        draw_rule_input(D2D1::RectF(l, y, r, y + fh), rule_field(k, false), row.placeholder);
        y += fh + kGapItem;
        const float xh = rule_field_height(rule_field(k, true), r - l - kExceptW, kButtonH);
        draw_mid(L"except", l, y + kButtonH * 0.5f, l + kExceptW - kGapTight, fmt_small_right_.Get(), kTextSecondary);
        draw_rule_input(D2D1::RectF(l + kExceptW, y, r, y + xh), rule_field(k, true), L"None");
        y += xh;
        if (rules_problem_.set < 0 && rules_problem_.field == row.kind && !(typing_app && row.kind == MatchKind::Exe)) y = form_error(l, y, r, problem);
    }
    y = draw_rule_sets(l, y, r, first);
    if (in_rule_sets_.size() < rule_match::kMaxAll || rule_rows_ != (modal_ == ModalKind::CountIdle ? 0b0111 : 0b1111)) {
        if (!first) y += kGapCard;
        else if (whitelist) y = form_label(l, y, r, L"Allowed apps and sites");
        const D2D1_RECT_F ar = D2D1::RectF(l, y, l + button_w(L"Add Match ▾"), y + kButtonH);
        draw_button(ar, L"Add Match ▾", "mr_add", kBtn, [this, ar]() { show_add_rule_menu(ar); });
        y += kButtonH;
    }
    // An optional whitelist with only exclusions: told here, since nothing else in the dialog would
    return whitelist && rules_problem_.field == MatchKind::None ? form_error(l, y, r, problem) : y;
}

// The combinations: app, title and URL of each, all of which must match.
float AppWindow::draw_rule_sets(float l, float y, float r, bool& first) {
    const bool whitelist = modal_ == ModalKind::NewBlock;
    constexpr float kWordW = 60.0f;
    for (size_t i = 0; i < in_rule_sets_.size(); ++i) {
        if (!first) y += kGapCard;
        first = false;
        draw_remove(r, y + kCap13 * 0.5f, "mr_s" + std::to_string(i), [this, i]() {
            in_rule_sets_.erase(in_rule_sets_.begin() + static_cast<std::ptrdiff_t>(i));
            if (set_of(focused_field_) >= 0) focused_field_ = TextFieldId::None;
            close_app_suggestions();
        });
        const std::wstring_view name = whitelist ? L"Allowed combination" : L"Combination";
        draw_cap(L"All of these must match", l + std::ceil(measure_text_w(name, fmt_label_.Get())) + kGapItem, y, r - 28.0f, fmt_small_.Get(), kTextSecondary);
        y = form_label(l, y, r - 28.0f, name);
        bool top = true;
        for (int part = 0; part < kSetParts; ++part) {
            const TextFieldId id = set_field(i, part);
            // Only one that came from the phone has a package
            if (part == 3 && in_rule_sets_[i][3].empty() && focused_field_ != id) continue;
            if (!top) y += kGapItem;
            top = false;
            const float h = rule_field_height(id, r - l - kWordW, kButtonH);
            draw_mid(kSetPartsOf[part].word, l, y + kButtonH * 0.5f, l + kWordW - kGapTight, fmt_small_right_.Get(), kTextSecondary);
            draw_rule_input(D2D1::RectF(l + kWordW, y, r, y + h), id, L"Any");
            y += h;
        }
        // One still being filled in is not told off
        const bool typing = set_of(focused_field_) == static_cast<int>(i) && !modal_submit_attempted_;
        if (rules_problem_.set == static_cast<int>(i) && !typing) y = form_error(l, y, r, to_wide(rules_problem_.message));
    }
    return y;
}

// What the rules would have counted in the last 7 days, and what the exclusions kept out.
float AppWindow::draw_rules_preview(float l, float y, float r) {
    if (!rules_problem_.message.empty()) return y;
    constexpr float kSpare = (kRowH - kCap14) * 0.5f;
    const auto section = [&](const wchar_t* title, int64_t seconds, const std::vector<MatchPreviewRow>& rows) {
        y = form_label(l, y + kGapCard, r, title, seconds > 0 ? format_duration_hm(seconds) : std::wstring());
        if (rows.empty()) {
            y = draw_cap(L"Nothing matched.", l, y, r, fmt_small_.Get(), kTextSecondary);
            return;
        }
        y += 8.0f - kSpare;
        for (size_t i = 0; i < rows.size(); ++i) {
            const float mid = y + kRowH * 0.5f;
            if (i > 0) draw_line(l, r, y);
            draw_mid(to_wide(rule_match::describe(rows[i].kind, rows[i].app, rows[i].text)), l, mid, r - 96.0f, fmt_body_.Get(), kTextPrimary);
            draw_mid(format_duration_hm(rows[i].seconds), r - 90.0f, mid, r, fmt_body_right_.Get(), kTextSecondary);
            y += kRowH;
        }
        y -= kSpare;
    };
    section(L"Last 7 days", rules_preview_.total_seconds, rules_preview_.rows);
    if (rules_preview_.excluded_seconds > 0) section(L"Excluded", rules_preview_.excluded_seconds, rules_preview_.excluded_rows);
    return y;
}

float AppWindow::rule_field_trail(TextFieldId id) const {
    return (is_app_rule_field(id) && !rule_apps_.empty()) ? 30.0f : 0.0f;
}

// A rule's text field. App fields end in a chevron that opens the recent-apps list.
void AppWindow::draw_rule_input(D2D1_RECT_F r, TextFieldId id, const wchar_t* placeholder) {
    const float kChevronW = rule_field_trail(id);
    draw_text_input(r, id, *rule_field_buffer(id), placeholder, kChevronW);
    if (kChevronW <= 0.0f) return;
    if (suggest_.open && suggest_.field == id) suggest_.anchor = r;

    const uint64_t hk = hash_cstr(("mr_c" + std::to_string(static_cast<int>(id))).c_str());
    const float hv = hover_amount(hk);
    const D2D1_RECT_F c = D2D1::RectF(r.right - kChevronW, r.top + 2.0f, r.right - 2.0f, r.top + kButtonH - 2.0f);
    if (hv > 0.01f) fill_rrect(c, kCtlRadius, rgba(255, 255, 255, 0.08f * hv));
    draw_text(L"▾", c, fmt_small_mid_.Get(), lerp_col(kTextSecondary, kTextPrimary, hv));
    const D2D1_RECT_F hr = clip_hit_rect(c);
    if (hr.right <= hr.left) return;
    buttons_.push_back(HitButton{hr, hk, [this, id]() {
        const bool was_open = suggest_.open && suggest_.field == id;
        focused_field_ = id;
        caret_to_end();
        if (was_open) close_app_suggestions();
        else open_app_suggestions(id, /*typing=*/false);
    }, true});
}

void AppWindow::show_add_rule_menu(D2D1_RECT_F anchor) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    const int kinds = modal_ == ModalKind::CountIdle ? 3 : 4; // Android has no such list
    for (int k = 0; k < kinds; ++k) {
        if (!(rule_rows_ & (1u << k))) AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(k + 1), kRuleKinds[k].menu_label);
    }
    if (in_rule_sets_.size() < rule_match::kMaxAll) {
        if (GetMenuItemCount(menu) > 0) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, 5, L"Combination");
    }
    const float px = dpi_ / 96.0f;
    POINT pt{static_cast<LONG>(std::lround(anchor.left * px)), static_cast<LONG>(std::lround(anchor.bottom * px))};
    ClientToScreen(hwnd_, &pt);
    const int cmd = static_cast<int>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, 0, hwnd_, nullptr));
    DestroyMenu(menu);
    if (cmd >= 1 && cmd <= 4) {
        rule_rows_ = static_cast<uint8_t>(rule_rows_ | (1u << (cmd - 1)));
        focused_field_ = rule_field(cmd - 1, false);
        focused_btn_hash_ = 0;
        caret_to_end();
        reveal_focus_ = true;
    } else if (cmd == 5) {
        in_rule_sets_.emplace_back();
        focused_field_ = set_field(in_rule_sets_.size() - 1, 0);
        focused_btn_hash_ = 0;
        caret_to_end();
        reveal_focus_ = true;
    }
    request_redraw();
}

// ----------------------------------------------------------------------------
// The terminals dialog: two lists of apps, and what they find in the terminals open now
// ----------------------------------------------------------------------------

void AppWindow::show_terminal_lists(const terminals::Lists& l) {
    in_terminals_ = {to_wide(l.terminals), to_wide(l.shells)};
    terminals_key_.clear();
}

terminals::Lists AppWindow::typed_terminals() const {
    return {PlatformWin::to_utf8(in_terminals_[0]), PlatformWin::to_utf8(in_terminals_[1])};
}

// Once a second while the dialog is open, and with every change to a list.
void AppWindow::refresh_terminal_preview() {
    const terminals::Lists typed = typed_terminals();
    const std::string key = typed.terminals + "\n" + typed.shells;
    const uint64_t ms = GetTickCount64();
    if (key == terminals_key_ && ms - terminals_ms_ < 1000) return;
    if (key != terminals_key_) terminals_after_ = terminals::edit(terminals_, typed, category_rules_, rule_windows_, now_epoch(), settings_.daily_reset_hour, &terminals_because_);
    terminals_key_ = key;
    terminals_ms_ = ms;
    terminal_rows_.clear();
    std::vector<OpenTerminal> open;
    if (qa_terminals_) std::copy_if(qa_terminals_->begin(), qa_terminals_->end(), std::back_inserter(open), [&](const OpenTerminal& t) { return terminals::lists_name(typed.terminals, t.app); });
    else if (!qa_mode_) open = open_terminals(typed);
    for (const OpenTerminal& t : open) terminal_rows_.emplace_back(to_wide(t.app), to_wide(terminals::preview(t.sessions)));
}

// ----------------------------------------------------------------------------
// Recent apps: suggestions for an app field, which stays a text field throughout
// ----------------------------------------------------------------------------

bool AppWindow::is_app_rule_field(TextFieldId id) noexcept {
    return id == TextFieldId::RuleExe || id == TextFieldId::RuleNotExe || is_terminal_field(id) ||
           (set_of(id) >= 0 && (static_cast<int>(id) - kFirstSetField) % kSetParts == 0);
}

void AppWindow::open_app_suggestions(TextFieldId id, bool typing) {
    if (rule_apps_.empty()) return;
    suggest_ = AppSuggest{};
    suggest_.open = true;
    suggest_.field = id;
    suggest_.typing = typing;
    suggest_.highlighted = typing ? 0 : -1; // while typing, Enter takes the first suggestion
    reveal_focus_ = true;
    request_redraw();
}

void AppWindow::close_app_suggestions() {
    suggest_ = AppSuggest{};
    request_redraw();
}

std::string AppWindow::typed_app_entry() {
    const std::wstring& buf = *rule_field_buffer(suggest_.field);
    const auto [from, to] = entry_at(buf, focused_field_ == suggest_.field ? edit_state().caret : buf.size());
    return text::trim_ascii(PlatformWin::to_utf8(buf.substr(from, to - from)));
}

// The list narrows to what is being typed, in any case: picking supplies the exact name.
std::vector<const WindowTime*> AppWindow::app_suggestions() {
    std::vector<const WindowTime*> out;
    if (!suggest_.open) return out;
    const std::string typed = suggest_.typing ? typed_app_entry() : std::string();
    const std::string lower = text::to_lower_ascii(typed);
    for (const auto& a : rule_apps_) {
        if (!typed.empty() && a.app == typed) return {}; // already complete
        if (typed.empty() || text::to_lower_ascii(a.app).find(lower) != std::string::npos) out.push_back(&a);
    }
    return out;
}

// Completes the entry being typed; from the open list, adds the app or takes a ticked one out.
void AppWindow::pick_app_suggestion(const std::string& app) {
    std::wstring& buf = *rule_field_buffer(suggest_.field);
    std::vector<std::string> names;
    if (suggest_.typing) {
        const auto [from, to] = entry_at(buf, edit_state().caret);
        names = rule_match::exe_names(PlatformWin::to_utf8(buf.substr(0, from)) + "," + app + "," + PlatformWin::to_utf8(buf.substr(to)));
    } else {
        names = rule_match::exe_names(PlatformWin::to_utf8(buf));
        const auto at = std::find(names.begin(), names.end(), app);
        if (at == names.end()) names.push_back(app);
        else names.erase(at);
    }
    std::string joined;
    for (const auto& n : names) joined += (joined.empty() ? "" : ", ") + n;
    buf = to_wide(joined);
    focused_field_ = suggest_.field;
    caret_to_end();
    suggest_.typing = false;
    request_redraw();
}

void AppWindow::rule_text_edited() {
    if (!is_app_rule_field(focused_field_)) return;
    open_app_suggestions(focused_field_, /*typing=*/true);
}

bool AppWindow::app_suggestions_key(WPARAM vk) {
    if (!suggest_.open) {
        if (vk != VK_DOWN || !is_app_rule_field(focused_field_) || rule_apps_.empty()) return false;
        open_app_suggestions(focused_field_, /*typing=*/false);
        suggest_.highlighted = 0;
        return true;
    }
    const auto list = app_suggestions();
    const int n = static_cast<int>(list.size());
    if (vk == VK_TAB || n == 0) {
        if (vk == VK_TAB || vk == VK_ESCAPE || vk == VK_RETURN) close_app_suggestions();
        return false; // nothing was showing, or focus moves on: the key keeps its usual meaning
    }
    switch (vk) {
    case VK_ESCAPE:
        close_app_suggestions();
        return true;
    case VK_DOWN:
    case VK_UP: {
        int& hi = suggest_.highlighted;
        hi = vk == VK_DOWN ? std::min(n - 1, hi + 1) : std::max(0, hi - 1);
        suggest_.first = std::clamp(suggest_.first, std::max(0, hi - kSuggestRows + 1), hi);
        request_redraw();
        return true;
    }
    case VK_RETURN:
        if (suggest_.highlighted < 0 || suggest_.highlighted >= n) { close_app_suggestions(); return false; }
        pick_app_suggestion(list[static_cast<size_t>(suggest_.highlighted)]->app);
        close_app_suggestions();
        return true;
    default:
        return false;
    }
}

bool AppWindow::app_suggestions_press(float x, float y) {
    if (!suggest_.open) return false;
    if (suggest_.rect.right > suggest_.rect.left && pt_in_rect(x, y, suggest_.rect)) {
        // Fields under the list never take the press
        for (auto it = buttons_.rbegin(); it != buttons_.rend(); ++it) {
            if (!pt_in_rect(x, y, it->rect)) continue;
            pressed_btn_hash_ = it->hash;
            break;
        }
        request_redraw();
        return true;
    }
    if (pt_in_rect(x, y, suggest_.anchor)) return false;
    close_app_suggestions();
    return !pt_in_rect(x, y, modal_rect_); // outside the dialog, the first press only closes the list
}

bool AppWindow::app_suggestions_wheel(int delta) {
    if (!suggest_.open || !pt_in_rect(mouse_x_, mouse_y_, suggest_.rect)) return false;
    suggest_.first += delta > 0 ? -2 : 2; // clamped while drawing
    request_redraw();
    return true;
}

void AppWindow::draw_app_suggestions(float h) {
    suggest_.rect = D2D1::RectF(0, 0, 0, 0);
    const D2D1_RECT_F a = suggest_.anchor;
    // Follows its field while the dialog scrolls, and hides with it
    if (a.right <= a.left || a.top < modal_body_clip_.top - 4.0f || a.bottom > modal_body_clip_.bottom + 4.0f) return;
    const auto list = app_suggestions();
    const int n = static_cast<int>(list.size());
    if (n == 0) return;

    constexpr float kPad = 6.0f, kHead = 30.0f;
    const int shown = std::min(n, kSuggestRows);
    suggest_.first = std::clamp(suggest_.first, 0, n - shown);
    const float ph = kPad + kHead + kSuggestRowH * static_cast<float>(shown) + kPad;
    float top = a.bottom + 4.0f;
    if (top + ph > h - 8.0f) top = std::max(8.0f, a.top - ph - 4.0f);
    const D2D1_RECT_F p = D2D1::RectF(a.left, std::floor(top), a.right, std::floor(top + ph));
    suggest_.rect = p;

    fill_rrect(p, kCardRadius, kPopup);
    buttons_.push_back(HitButton{p, hash_id("sg_eat", 6), []() {}, true});

    const float l = p.left + kPad, r = p.right - kPad;
    float y = p.top + kPad;
    draw_mid(L"Recent apps", l + 8.0f, y + kHead * 0.5f, r - 100.0f, fmt_small_.Get(), kTextSecondary);
    draw_mid(L"Last 7 days", r - 100.0f, y + kHead * 0.5f, r - 8.0f, fmt_small_right_.Get(), kTextSecondary);
    y += kHead;

    const std::vector<std::string> added = rule_match::exe_names(PlatformWin::to_utf8(*rule_field_buffer(suggest_.field)));
    char id[24]{};
    for (int i = suggest_.first; i < suggest_.first + shown; ++i) {
        const WindowTime& app = *list[static_cast<size_t>(i)];
        const D2D1_RECT_F row = D2D1::RectF(l, y, r, y + kSuggestRowH);
        std::snprintf(id, sizeof(id), "sg_%d", i);
        const uint64_t hk = hash_cstr(id);
        const float hv = hover_amount(hk);
        const float mid = y + kSuggestRowH * 0.5f;
        if (i == suggest_.highlighted) fill_rrect(row, kCtlRadius, kSegOn);
        else if (hv > 0.01f) fill_rrect(row, kCtlRadius, rgba(255, 255, 255, 0.08f * hv));
        if (std::find(added.begin(), added.end(), app.app) != added.end()) draw_mid(L"✓", l + 8.0f, mid, l + 26.0f, fmt_small_.Get(), kAccent);
        draw_mid(to_wide(app.app), l + 28.0f, mid, r - 96.0f, fmt_body_.Get(), kTextPrimary);
        draw_mid(format_duration_hm(app.seconds), r - 92.0f, mid, r - 8.0f, fmt_fine_right_.Get(), kTextSecondary);
        buttons_.push_back(HitButton{row, hk, [this, name = app.app]() { pick_app_suggestion(name); }, true});
        y += kSuggestRowH;
    }
    if (n > shown) {
        // A quiet thumb: there is more below
        const float track = kSuggestRowH * static_cast<float>(shown);
        const float th = std::max(20.0f, track * static_cast<float>(shown) / static_cast<float>(n));
        const float ty = y - track + (track - th) * static_cast<float>(suggest_.first) / static_cast<float>(n - shown);
        brush_->SetColor(rgba(190, 220, 250, 0.30f));
        dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(p.right - 5.0f, ty, p.right - 2.0f, ty + th), 1.5f, 1.5f), brush_.Get());
    }
}

} // namespace lucent::win
