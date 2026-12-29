#pragma once

#include "lucent/sqlite_store.hpp"

#include <windows.h>

#include <array>
#include <cstdint>

namespace lucent::win::keyboard {

// A full-size US keyboard. A key's place in this list is where its presses are counted and stored, so new keys
// only ever go at the end. Places are in key widths from the top left; `ext` tells a key from its numpad twin.
struct Key {
    const wchar_t* label;
    uint32_t vk;
    bool ext;
    float x, y, w, h;
};

inline constexpr std::array<Key, SqliteStore::PersistedTelemetry::kKeys> kKeys{{
    {L"Q", 'Q', false, 1.5f, 2.3f, 1.0f, 1.0f},
    {L"W", 'W', false, 2.5f, 2.3f, 1.0f, 1.0f},
    {L"E", 'E', false, 3.5f, 2.3f, 1.0f, 1.0f},
    {L"R", 'R', false, 4.5f, 2.3f, 1.0f, 1.0f},
    {L"T", 'T', false, 5.5f, 2.3f, 1.0f, 1.0f},
    {L"Y", 'Y', false, 6.5f, 2.3f, 1.0f, 1.0f},
    {L"U", 'U', false, 7.5f, 2.3f, 1.0f, 1.0f},
    {L"I", 'I', false, 8.5f, 2.3f, 1.0f, 1.0f},
    {L"O", 'O', false, 9.5f, 2.3f, 1.0f, 1.0f},
    {L"P", 'P', false, 10.5f, 2.3f, 1.0f, 1.0f},
    {L"Backspace", VK_BACK, false, 13.0f, 1.3f, 2.0f, 1.0f},
    {L"A", 'A', false, 1.75f, 3.3f, 1.0f, 1.0f},
    {L"S", 'S', false, 2.75f, 3.3f, 1.0f, 1.0f},
    {L"D", 'D', false, 3.75f, 3.3f, 1.0f, 1.0f},
    {L"F", 'F', false, 4.75f, 3.3f, 1.0f, 1.0f},
    {L"G", 'G', false, 5.75f, 3.3f, 1.0f, 1.0f},
    {L"H", 'H', false, 6.75f, 3.3f, 1.0f, 1.0f},
    {L"J", 'J', false, 7.75f, 3.3f, 1.0f, 1.0f},
    {L"K", 'K', false, 8.75f, 3.3f, 1.0f, 1.0f},
    {L"L", 'L', false, 9.75f, 3.3f, 1.0f, 1.0f},
    {L"Enter", VK_RETURN, false, 12.75f, 3.3f, 2.25f, 1.0f},
    {L"Shift", VK_SHIFT, false, 0.0f, 4.3f, 2.25f, 1.0f},
    {L"Z", 'Z', false, 2.25f, 4.3f, 1.0f, 1.0f},
    {L"X", 'X', false, 3.25f, 4.3f, 1.0f, 1.0f},
    {L"C", 'C', false, 4.25f, 4.3f, 1.0f, 1.0f},
    {L"V", 'V', false, 5.25f, 4.3f, 1.0f, 1.0f},
    {L"B", 'B', false, 6.25f, 4.3f, 1.0f, 1.0f},
    {L"N", 'N', false, 7.25f, 4.3f, 1.0f, 1.0f},
    {L"M", 'M', false, 8.25f, 4.3f, 1.0f, 1.0f},
    {L"Space", VK_SPACE, false, 3.75f, 5.3f, 6.25f, 1.0f},
    {L"Esc", VK_ESCAPE, false, 0.0f, 0.0f, 1.0f, 1.0f},
    {L"F1", VK_F1, false, 2.0f, 0.0f, 1.0f, 1.0f},
    {L"F2", VK_F2, false, 3.0f, 0.0f, 1.0f, 1.0f},
    {L"F3", VK_F3, false, 4.0f, 0.0f, 1.0f, 1.0f},
    {L"F4", VK_F4, false, 5.0f, 0.0f, 1.0f, 1.0f},
    {L"F5", VK_F5, false, 6.5f, 0.0f, 1.0f, 1.0f},
    {L"F6", VK_F6, false, 7.5f, 0.0f, 1.0f, 1.0f},
    {L"F7", VK_F7, false, 8.5f, 0.0f, 1.0f, 1.0f},
    {L"F8", VK_F8, false, 9.5f, 0.0f, 1.0f, 1.0f},
    {L"F9", VK_F9, false, 11.0f, 0.0f, 1.0f, 1.0f},
    {L"F10", VK_F10, false, 12.0f, 0.0f, 1.0f, 1.0f},
    {L"F11", VK_F11, false, 13.0f, 0.0f, 1.0f, 1.0f},
    {L"F12", VK_F12, false, 14.0f, 0.0f, 1.0f, 1.0f},
    {L"`", VK_OEM_3, false, 0.0f, 1.3f, 1.0f, 1.0f},
    {L"1", '1', false, 1.0f, 1.3f, 1.0f, 1.0f},
    {L"2", '2', false, 2.0f, 1.3f, 1.0f, 1.0f},
    {L"3", '3', false, 3.0f, 1.3f, 1.0f, 1.0f},
    {L"4", '4', false, 4.0f, 1.3f, 1.0f, 1.0f},
    {L"5", '5', false, 5.0f, 1.3f, 1.0f, 1.0f},
    {L"6", '6', false, 6.0f, 1.3f, 1.0f, 1.0f},
    {L"7", '7', false, 7.0f, 1.3f, 1.0f, 1.0f},
    {L"8", '8', false, 8.0f, 1.3f, 1.0f, 1.0f},
    {L"9", '9', false, 9.0f, 1.3f, 1.0f, 1.0f},
    {L"0", '0', false, 10.0f, 1.3f, 1.0f, 1.0f},
    {L"-", VK_OEM_MINUS, false, 11.0f, 1.3f, 1.0f, 1.0f},
    {L"=", VK_OEM_PLUS, false, 12.0f, 1.3f, 1.0f, 1.0f},
    {L"Tab", VK_TAB, false, 0.0f, 2.3f, 1.5f, 1.0f},
    {L"[", VK_OEM_4, false, 11.5f, 2.3f, 1.0f, 1.0f},
    {L"]", VK_OEM_6, false, 12.5f, 2.3f, 1.0f, 1.0f},
    {L"\\", VK_OEM_5, false, 13.5f, 2.3f, 1.5f, 1.0f},
    {L"Caps", VK_CAPITAL, false, 0.0f, 3.3f, 1.75f, 1.0f},
    {L";", VK_OEM_1, false, 10.75f, 3.3f, 1.0f, 1.0f},
    {L"'", VK_OEM_7, false, 11.75f, 3.3f, 1.0f, 1.0f},
    {L",", VK_OEM_COMMA, false, 9.25f, 4.3f, 1.0f, 1.0f},
    {L".", VK_OEM_PERIOD, false, 10.25f, 4.3f, 1.0f, 1.0f},
    {L"/", VK_OEM_2, false, 11.25f, 4.3f, 1.0f, 1.0f},
    {L"Ctrl", VK_CONTROL, false, 0.0f, 5.3f, 1.25f, 1.0f},
    {L"Win", VK_LWIN, true, 1.25f, 5.3f, 1.25f, 1.0f},
    {L"Alt", VK_MENU, false, 2.5f, 5.3f, 1.25f, 1.0f},
    {L"Alt", VK_MENU, true, 10.0f, 5.3f, 1.25f, 1.0f},
    {L"Win", VK_RWIN, true, 11.25f, 5.3f, 1.25f, 1.0f},
    {L"Menu", VK_APPS, true, 12.5f, 5.3f, 1.25f, 1.0f},
    {L"Ctrl", VK_CONTROL, true, 13.75f, 5.3f, 1.25f, 1.0f},
    {L"PrtSc", VK_SNAPSHOT, true, 15.25f, 0.0f, 1.0f, 1.0f},
    {L"ScrLk", VK_SCROLL, false, 16.25f, 0.0f, 1.0f, 1.0f},
    {L"Pause", VK_PAUSE, false, 17.25f, 0.0f, 1.0f, 1.0f},
    {L"Ins", VK_INSERT, true, 15.25f, 1.3f, 1.0f, 1.0f},
    {L"Home", VK_HOME, true, 16.25f, 1.3f, 1.0f, 1.0f},
    {L"PgUp", VK_PRIOR, true, 17.25f, 1.3f, 1.0f, 1.0f},
    {L"Del", VK_DELETE, true, 15.25f, 2.3f, 1.0f, 1.0f},
    {L"End", VK_END, true, 16.25f, 2.3f, 1.0f, 1.0f},
    {L"PgDn", VK_NEXT, true, 17.25f, 2.3f, 1.0f, 1.0f},
    {L"↑", VK_UP, true, 16.25f, 4.3f, 1.0f, 1.0f},
    {L"←", VK_LEFT, true, 15.25f, 5.3f, 1.0f, 1.0f},
    {L"↓", VK_DOWN, true, 16.25f, 5.3f, 1.0f, 1.0f},
    {L"→", VK_RIGHT, true, 17.25f, 5.3f, 1.0f, 1.0f},
    {L"Num", VK_NUMLOCK, false, 18.5f, 1.3f, 1.0f, 1.0f},
    {L"/", VK_DIVIDE, true, 19.5f, 1.3f, 1.0f, 1.0f},
    {L"*", VK_MULTIPLY, false, 20.5f, 1.3f, 1.0f, 1.0f},
    {L"−", VK_SUBTRACT, false, 21.5f, 1.3f, 1.0f, 1.0f},
    {L"+", VK_ADD, false, 21.5f, 2.3f, 1.0f, 2.0f},
    {L"Enter", VK_RETURN, true, 21.5f, 4.3f, 1.0f, 2.0f},
    {L".", VK_DECIMAL, false, 20.5f, 5.3f, 1.0f, 1.0f},
    {L"0", VK_NUMPAD0, false, 18.5f, 5.3f, 2.0f, 1.0f},
    {L"1", VK_NUMPAD1, false, 18.5f, 4.3f, 1.0f, 1.0f},
    {L"2", VK_NUMPAD2, false, 19.5f, 4.3f, 1.0f, 1.0f},
    {L"3", VK_NUMPAD3, false, 20.5f, 4.3f, 1.0f, 1.0f},
    {L"4", VK_NUMPAD4, false, 18.5f, 3.3f, 1.0f, 1.0f},
    {L"5", VK_NUMPAD5, false, 19.5f, 3.3f, 1.0f, 1.0f},
    {L"6", VK_NUMPAD6, false, 20.5f, 3.3f, 1.0f, 1.0f},
    {L"7", VK_NUMPAD7, false, 18.5f, 2.3f, 1.0f, 1.0f},
    {L"8", VK_NUMPAD8, false, 19.5f, 2.3f, 1.0f, 1.0f},
    {L"9", VK_NUMPAD9, false, 20.5f, 2.3f, 1.0f, 1.0f},
}};

inline constexpr int kShift = 21; // both Shift keys count as one
inline constexpr Key kRightShift{L"Shift", VK_SHIFT, false, 12.25f, 4.3f, 2.75f, 1.0f};
inline constexpr float kUnitsWide = 22.5f, kUnitsHigh = 6.3f;

// Where a press is counted, or -1. With Num Lock off the numpad sends the navigation keys, without `ext`.
constexpr int index_of(uint32_t vk, bool ext) noexcept {
    if (vk == VK_LSHIFT || vk == VK_RSHIFT) vk = VK_SHIFT;
    if (!ext) {
        switch (vk) {
        case VK_INSERT: vk = VK_NUMPAD0; break;
        case VK_END:    vk = VK_NUMPAD1; break;
        case VK_DOWN:   vk = VK_NUMPAD2; break;
        case VK_NEXT:   vk = VK_NUMPAD3; break;
        case VK_LEFT:   vk = VK_NUMPAD4; break;
        case VK_CLEAR:  vk = VK_NUMPAD5; break;
        case VK_RIGHT:  vk = VK_NUMPAD6; break;
        case VK_HOME:   vk = VK_NUMPAD7; break;
        case VK_UP:     vk = VK_NUMPAD8; break;
        case VK_PRIOR:  vk = VK_NUMPAD9; break;
        case VK_DELETE: vk = VK_DECIMAL; break;
        default: break;
        }
    }
    int found = -1;
    for (size_t i = 0; i < kKeys.size(); ++i) {
        if (kKeys[i].vk != vk) continue;
        if (kKeys[i].ext == ext) return static_cast<int>(i);
        if (found < 0) found = static_cast<int>(i); // a keyboard that marks it otherwise
    }
    return found;
}

static_assert(index_of('Q', false) == 0 && index_of(VK_BACK, false) == 10 && index_of(VK_RSHIFT, false) == kShift && index_of(VK_SPACE, false) == 29);
static_assert(index_of(VK_RETURN, false) == 20 && index_of(VK_RETURN, true) != 20 && index_of(VK_HOME, true) != index_of(VK_HOME, false));

} // namespace lucent::win::keyboard
