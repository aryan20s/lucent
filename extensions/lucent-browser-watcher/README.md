# Lucent Browser Watcher & Guard (Manifest V3)

Tracks active non-private browser tabs in Lucent's local ActivityWatch engine and provides **per-tab 32px blur + per-tab audio muting** when a website hits its daily limit or is blocked during a `Focused`/`Lockdown` block — without blocking or muting your other tabs.

Limits with **Check in every** set show a usage check-in in the tab at each interval (e.g. *20 / 60 min*). The tab keeps playing; Lucent's timer for that limit stays paused until you choose **Keep Using** (or Esc) or **Close Tab**.

## Load Unpacked

### Chrome / Edge / Brave / Arc / Vivaldi
1. Open `chrome://extensions` (or `edge://extensions`).
2. Enable **Developer mode** (top right).
3. Click **Load unpacked** and select this folder (`extensions/lucent-browser-watcher`).

### Firefox / Zen Browser
1. Open `about:debugging#/runtime/this-firefox`.
2. Click **Load Temporary Add-on…** and select `manifest.json` in this folder.
3. If prompted, click **Allow Access** — Firefox needs site access granted before the block overlay can appear (also toggleable under `about:addons` → Lucent → Permissions).

> Communicates exclusively with `http://127.0.0.1:56100` (your local Lucent desktop app). Private / Incognito tabs are ignored.
