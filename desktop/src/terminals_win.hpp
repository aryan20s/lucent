#pragma once

#include "lucent/terminals.hpp"

#include <windows.h>

#include <string>
#include <vector>

// What runs inside the terminals that are open (lucent/terminals.hpp), read from the process list. UI thread only.
namespace lucent::win {

struct OpenTerminal {
    std::string app;
    std::vector<terminals::Session> sessions;
};

// The program the time of a terminal's window goes to, or empty for the terminal itself.
std::string program_in_terminal(DWORD terminal_pid, const terminals::Lists& lists);

// Every terminal of the list with a window on the screen or in the taskbar, one per process.
std::vector<OpenTerminal> open_terminals(const terminals::Lists& lists);

} // namespace lucent::win
