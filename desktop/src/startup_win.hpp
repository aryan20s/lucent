#pragma once

// Starting Lucent, in the tray, when the user signs in to Windows.
namespace lucent::win::startup {

// On through the sign-in task set() makes, or a shortcut to this program the user put in the Startup folder.
bool enabled();
// Off removes both. False when Windows refused; nothing changed then.
bool set(bool on);

} // namespace lucent::win::startup