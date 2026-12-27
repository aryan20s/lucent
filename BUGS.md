# Lucent bugs

From a code review and an end-to-end test on 27 December 2026.

- **[live]** reproduced in the running app
- **[harness]** reproduced by calling the core directly
- no tag: found by reading the code, not triggered

## Blocking: high

- [x] **[live]** **A site or app with a daily limit is blocked outright during a Focused or Lockdown Work block**, with no Tier 3 check, even at 0 minutes used. A Gemini Allow does not lift it; only an approved appeal does. This is why an on-topic YouTube video was blocked. Decided: judge by content (see below). `guard_engine.cpp:327-332`
- [x] **[live]** **Blocking stops while any reminder is unanswered.** `app_window.cpp`, `else if (!reminder_win_.is_visible())` in `sample_activity_and_guard`
- [x] **[live]** **Starting any other block replaces a strict one**, with no exit dialog, reason or session log. A Gentle reminder's `Start Block` is enough. `scheduler.cpp:162-218`
- [x] **[live]** **The whole browser window is covered instead of the tab** while a new page is still loading or has not been reported yet. It stays if the cover takes focus. `app_window.cpp:1134-1175`
- [x] **A block cover never re-checks while it has focus.** `app_window.cpp:1037-1046`
- [x] **[live]** **The localhost API trusts anyone.** A request with a foreign `Origin` read the block's title and saved a permanent Allow. `activity_watcher_win.cpp:300-343`
- [x] **[live]** **A restart gives a running block its full time again.** `scheduler.cpp:147-156`
- [x] **[harness]** Lockdown behaves the same as Focused. Pausing turns either off, and neither applies to Hobby or Fun blocks. `guard_engine.cpp:244-247`
- [x] With keyboard and mouse statistics off, daily limits do not reset at rollover. `app_window.cpp:921-931`

## Blocking and recognition: medium

- [x] **[live]** **Appeal… in a browser tab opens its dialog behind the browser**, so the button looks dead. Emergency Exit… likely does the same.
- [x] **[harness]** Sites are guessed from title substrings: `Dropbox.com` and `linux.com` become `x.com`; "Claude Monet" becomes `claude.ai`; "Amazon rainforest" becomes `amazon.com`; also YouTube and Discord. `activity.cpp:144-183`
- [x] **[harness]** `kaizen.exe` and `monarc.exe` are treated as browsers. Floorp, Thorium and Helium are not recognised.
- [x] **[harness]** An exe whose name contains `dwm.exe` is never blocked. `guard_engine.cpp:133-139`
- [x] **[harness]** Utility Access opens any page with "maps" in its title or address. `guard_engine.cpp:141-156`
- [x] **[harness]** On a new database, default Work sites such as Wikipedia skip Tier 3 entirely, which contradicts `MAIN_SPEC.md`.
- [x] A Tier 4 decline shows the raw `VERDICT: FAIL` prefix to the user. `app_window.cpp:1533`
- [x] Without the extension, Activity counts an inferred domain that limits ignore.
- [x] No record is kept of what was blocked or why.
- [x] Block messages run two sentences together: "(Focused) Tab is muted."

## Reminders and timer

- [x] **[harness]** **Park & Close silences Work blocks for good.** Nothing clears `parked_tomorrow`. `app_window_modals.cpp:1152`, `lucent_jni.cpp:1538`
- [x] **[harness]** A clock habit saved as `9:00` never fires, and the dialog accepts it.
- [x] **[harness]** An After Block habit fires at most once every 4 hours. Decide whether this is intended.
- [x] **[live]** Enter does nothing in the Full Exit reason field.
- [x] `snooze_count` is never reset, so after two delays every later one opens Adjust Block.
- [x] Shrinking a block and letting it run out logs only the shrunk length. `scheduler.cpp:272`
- [x] Android: a second delayed habit overwrites the first.
- [x] Off-Duty probably stays on past the daily reset if the PC never sleeps.
- [x] An instantly completed block logs 60 s.

## Other

- [x] Turning off keyboard and mouse statistics is not saved. `app_window_pages.cpp:1302`
- [x] Mouse movement and clicks are counted in password managers and private windows. `telemetry_win.cpp:181`
- [x] A failed `db_.open()` is ignored; the app runs without saving.
- [x] Detached Gemini threads capture `this` (shutdown race).
- [x] Tab titles over 255 characters can fail to pair with the extension.
- [x] Killing Lucent while it mutes an app may leave the app muted.
- [x] A very long episode number can crash `std::stoi`.
- [x] IDs are 24 bits; a collision silently overwrites a row.
- [x] Packed Chrome builds raise the 5 s heartbeat to 30 s, past the 20 s freshness window.
- [x] With "7 Days" selected, Progress still shows 20-day and 14-day charts.

## Decided: judge limited sites by content

During a Focused or Lockdown Work block, a site or app with a daily limit is judged on what is on screen, not blocked for having a limit.

- Send it through the normal checks: saved verdicts, then Tier 3, with Tier 4 on appeal.
- Time on it still counts toward the daily limit, including time Tier 3 allows.
- A used-up or 0 minute limit still blocks, whatever the content.
- Obvious drift (short-form video, social feeds) is still blocked without asking Tier 3.
- A failed check still blocks until Gemini is reachable.

## Proposed fix for the window cover
- Identify the browser from the process that owns the heartbeat's loopback connection (`GetExtendedTcpTable`).
- Never cover that browser until it closes. Known gap: disabling the extension mid-session leaves it uncovered.
- Keep covering private windows, where the extension does not report.
- Keep explicit app rules on the browser's own `.exe`.
- Send AI checks from the extension's report, not from the window title.
