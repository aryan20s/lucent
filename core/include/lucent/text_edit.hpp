#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

// Cursor and selection for a text field, apart from how it is drawn. Positions count UTF-16 units and
// never fall inside a surrogate pair. A field's text may be replaced at any time: positions past its
// end mean the end.
namespace lucent::text_edit {

inline constexpr size_t kEnd = static_cast<size_t>(-1);

struct State {
    size_t caret = kEnd;
    size_t anchor = kEnd; // the other end of the selection; equal to caret when nothing is selected
};

namespace detail {
inline bool low_surrogate(wchar_t c) noexcept { return c >= 0xDC00 && c <= 0xDFFF; }
inline size_t snap(std::wstring_view s, size_t pos) noexcept {
    pos = std::min(pos, s.size());
    return (pos > 0 && pos < s.size() && low_surrogate(s[pos])) ? pos - 1 : pos;
}
// Words, spaces, and everything else ("\\.", "([^/") are the three kinds of run Ctrl+arrow steps over
inline int kind(wchar_t c) noexcept {
    if (c == L' ' || c == L'\t') return 0;
    if ((c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') || c == L'_' || c >= 0x80) return 1;
    return 2;
}
} // namespace detail

inline void clamp(State& st, std::wstring_view s) noexcept {
    st.caret = detail::snap(s, st.caret);
    st.anchor = detail::snap(s, st.anchor);
}

inline bool has_selection(const State& st) noexcept { return st.caret != st.anchor; }
inline size_t first(const State& st) noexcept { return std::min(st.caret, st.anchor); }
inline size_t last(const State& st) noexcept { return std::max(st.caret, st.anchor); }

inline size_t prev(std::wstring_view s, size_t pos, bool word) noexcept {
    pos = detail::snap(s, pos);
    if (pos == 0) return 0;
    if (!word) return detail::snap(s, pos - 1);
    while (pos > 0 && detail::kind(s[pos - 1]) == 0) --pos;
    if (pos == 0) return 0;
    const int k = detail::kind(s[pos - 1]);
    while (pos > 0 && detail::kind(s[pos - 1]) == k) --pos;
    return pos;
}

inline size_t next(std::wstring_view s, size_t pos, bool word) noexcept {
    pos = detail::snap(s, pos);
    if (pos >= s.size()) return s.size();
    if (!word) return pos + ((pos + 1 < s.size() && detail::low_surrogate(s[pos + 1])) ? 2 : 1);
    const int k = detail::kind(s[pos]);
    while (pos < s.size() && detail::kind(s[pos]) == k) ++pos;
    while (pos < s.size() && detail::kind(s[pos]) == 0) ++pos;
    return pos;
}

inline void move_to(State& st, std::wstring_view s, size_t pos, bool extend) noexcept {
    st.caret = detail::snap(s, pos);
    if (!extend) st.anchor = st.caret;
}

// Left and Right: without Shift, a selection collapses to the side moved toward.
inline void step(State& st, std::wstring_view s, bool forward, bool word, bool extend) noexcept {
    clamp(st, s);
    if (!extend && !word && has_selection(st)) return move_to(st, s, forward ? last(st) : first(st), false);
    move_to(st, s, forward ? next(s, st.caret, word) : prev(s, st.caret, word), extend);
}

inline std::wstring selected(const State& st, const std::wstring& s) {
    State c = st;
    clamp(c, s);
    return s.substr(first(c), last(c) - first(c));
}

inline bool erase_selection(State& st, std::wstring& s) {
    clamp(st, s);
    if (!has_selection(st)) return false;
    const size_t at = first(st);
    s.erase(at, last(st) - at);
    st.caret = st.anchor = at;
    return true;
}

// Replaces the selection. Control characters are dropped (line breaks only without `lines`), and so is what
// would pass `max_len`.
inline void insert(State& st, std::wstring& s, std::wstring_view text, size_t max_len, bool lines = false) {
    erase_selection(st, s);
    std::wstring in;
    for (const wchar_t c : text) if ((c >= 32 && c != 127) || (lines && c == L'\n')) in.push_back(c);
    const size_t room = s.size() < max_len ? max_len - s.size() : 0;
    if (in.size() > room) in.resize(detail::snap(in, room));
    s.insert(st.caret, in);
    st.caret = st.anchor = st.caret + in.size();
}

// Backspace (`forward` false) and Delete: the selection, else a character or a word. True when text went.
inline bool erase(State& st, std::wstring& s, bool forward, bool word) {
    if (erase_selection(st, s)) return true;
    const size_t to = forward ? next(s, st.caret, word) : prev(s, st.caret, word);
    if (to == st.caret) return false;
    st.anchor = to;
    return erase_selection(st, s);
}

// The run of like characters around `pos`: what a double-click selects.
inline std::pair<size_t, size_t> word_at(std::wstring_view s, size_t pos) noexcept {
    if (s.empty()) return {0, 0};
    pos = std::min(detail::snap(s, pos), s.size() - 1);
    const int k = detail::kind(s[pos]);
    size_t a = pos, b = pos;
    while (a > 0 && detail::kind(s[a - 1]) == k) --a;
    while (b < s.size() && detail::kind(s[b]) == k) ++b;
    return {a, b};
}

} // namespace lucent::text_edit
