const HEARTBEAT_URL = "http://127.0.0.1:56100/api/v1/browser-heartbeat";
const ACTION_URL = "http://127.0.0.1:56100/api/v1/browser-action";
// Lucent answers only requests that carry this header or an extension origin: web pages can send neither.
const HEADERS = { "Content-Type": "application/json", "X-Lucent-Extension": "1" };
const api = typeof browser !== "undefined" ? browser : chrome;

const SITE_ORIGINS = ["*://*/*"];
const PERMISSIONS_PAGE = "permissions.html";

const lucentMutedTabs = new Set();

function isInspectableUrl(url) {
  return Boolean(url && (url.startsWith("http://") || url.startsWith("https://")));
}

async function hasSiteAccess() {
  try {
    return await api.permissions.contains({ origins: SITE_ORIGINS });
  } catch {
    return true;
  }
}

// Browsers keep extensions out of private windows until the user allows it. Lucent needs to know: private
// windows this extension cannot see are judged by their title instead.
async function hasPrivateAccess() {
  try {
    return Boolean(await api.extension.isAllowedIncognitoAccess());
  } catch {
    return false;
  }
}

// Firefox MV3 treats host_permissions as optional: the user may not have granted them,
// in which case content.js never loads and the shield cannot render.
async function promptForSiteAccess() {
  if (await hasSiteAccess()) return;
  const url = api.runtime.getURL(PERMISSIONS_PAGE);
  try {
    const open = await api.tabs.query({ url });
    if (open.length > 0) return;
    await api.tabs.create({ url });
  } catch {
    // Ignore.
  }
}

async function deliverGuardState(tabId, state) {
  try {
    await api.tabs.sendMessage(tabId, { type: "LUCENT_GUARD_STATE", ...state });
  } catch {
    // Tab may have been open before extension loaded; inject content.js then retry once.
    try {
      if (api.scripting && api.scripting.executeScript) {
        // Media first: content.js tells it to stop. A frame that refuses scripts must not stop the rest.
        const target = { tabId, allFrames: true };
        await api.scripting.executeScript({ target, files: ["media.js"], world: "MAIN" }).catch(() => {});
        await api.scripting.executeScript({ target, files: ["content.js"] });
        await api.tabs.sendMessage(tabId, { type: "LUCENT_GUARD_STATE", ...state });
      }
    } catch {
      // Restricted browser page, closed tab, or missing site access.
      if (state.blocked || state.checkin) await promptForSiteAccess();
    }
  }
}

async function applyTabVerdict(tab, verdict) {
  if (!tab || tab.id == null) return;
  if (verdict && verdict.blocked) {
    if (!tab.mutedInfo || !tab.mutedInfo.muted) {
      try {
        await api.tabs.update(tab.id, { muted: true });
        lucentMutedTabs.add(tab.id);
      } catch {
        // Ignore if tab closed.
      }
    }
    await deliverGuardState(tab.id, verdict);
  } else {
    if (lucentMutedTabs.has(tab.id)) {
      lucentMutedTabs.delete(tab.id);
      try {
        await api.tabs.update(tab.id, { muted: false });
      } catch {
        // Ignore if tab closed.
      }
    }
    // A usage check-in shows in the tab without muting it
    await deliverGuardState(tab.id, verdict && verdict.checkin ? verdict : { blocked: false });
  }
}

async function evaluateTab(tab, isActive) {
  if (!tab || tab.id == null || !isInspectableUrl(tab.url)) return;
  try {
    const resp = await fetch(HEARTBEAT_URL, {
      method: "POST",
      headers: HEADERS,
      body: JSON.stringify({
        url: tab.url,
        title: tab.title || "",
        privateAccess: await hasPrivateAccess(),
        active: Boolean(isActive),
        audible: Boolean(tab.audible)
      })
    });
    if (!resp.ok) return;
    const data = await resp.json();
    await applyTabVerdict(tab, data);
  } catch {
    // Lucent desktop app not running; lift any local shield cleanly.
    await applyTabVerdict(tab, { blocked: false });
  }
}

let lastReport = 0;

async function reportActiveTab() {
  lastReport = Date.now();
  try {
    const tabs = await api.tabs.query({ active: true, lastFocusedWindow: true });
    if (!tabs || tabs.length === 0) return;
    await evaluateTab(tabs[0], true);
  } catch {
    // Ignore transient browser errors.
  }
}

api.tabs.onActivated.addListener(() => {
  void reportActiveTab();
});

api.tabs.onUpdated.addListener((_tabId, changeInfo, tab) => {
  if (changeInfo.url || changeInfo.title || changeInfo.audible != null || changeInfo.status === "complete") {
    void evaluateTab(tab, Boolean(tab.active));
  }
});

api.tabs.onRemoved.addListener((tabId) => {
  lucentMutedTabs.delete(tabId);
});

api.windows.onFocusChanged.addListener((windowId) => {
  if (windowId !== api.windows.WINDOW_ID_NONE) {
    void reportActiveTab();
  }
});

api.runtime.onMessage.addListener((msg, sender) => {
  if (!msg || !msg.type) return;
  const tab = sender && sender.tab ? sender.tab : null;

  if (msg.type === "LUCENT_TICK") {
    // Two visible windows both tick: one report covers them
    if (Date.now() - lastReport >= 4000) void reportActiveTab();
  } else if (msg.type === "LUCENT_CLOSE_TAB" && tab && tab.id != null) {
    api.tabs.remove(tab.id).catch(() => {});
  } else if (msg.type === "LUCENT_APPEAL") {
    fetch(ACTION_URL, {
      method: "POST",
      headers: HEADERS,
      body: JSON.stringify({
        action: "appeal",
        context: msg.context || "general",
        cacheTarget: msg.cacheTarget || "",
        url: msg.url || (tab && tab.url) || "",
        domain: msg.domain || "",
        windowTitle: msg.windowTitle || (tab && tab.title) || "",
        target: msg.target || "",
        taskId: msg.taskId || ""
      })
    }).catch(() => {});
  } else if (msg.type === "LUCENT_CHECKIN") {
    const close = msg.choice === "close";
    fetch(ACTION_URL, {
      method: "POST",
      headers: HEADERS,
      body: JSON.stringify({
        action: close ? "checkin_close" : "checkin_keep",
        serviceId: msg.serviceId || "",
        mark: Number(msg.mark) || 0
      })
    })
      .catch(() => {})
      .finally(() => {
        if (close && tab && tab.id != null) api.tabs.remove(tab.id).catch(() => {});
      });
  } else if (msg.type === "LUCENT_EMERGENCY_EXIT") {
    fetch(ACTION_URL, {
      method: "POST",
      headers: HEADERS,
      body: JSON.stringify({ action: "emergency_exit" })
    }).catch(() => {});
  }
});

api.runtime.onInstalled.addListener(() => {
  void promptForSiteAccess();
});

api.permissions.onAdded.addListener(() => {
  void reportActiveTab();
});

// Packed Chrome builds run an alarm at most every 30 s, so it only covers tabs without content.js;
// a visible page sends LUCENT_TICK every 5 s itself.
api.alarms.create("lucent-heartbeat", { periodInMinutes: 0.5 });
api.alarms.onAlarm.addListener((alarm) => {
  if (alarm.name === "lucent-heartbeat") {
    void reportActiveTab();
  }
});

void reportActiveTab();
