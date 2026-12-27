(() => {
  const api = typeof browser !== "undefined" ? browser : chrome;
  const HOST_ID = "lucent-guard-shield-root";
  const SVG_NS = "http://www.w3.org/2000/svg";
  const MEDIA_EVENT = "lucent-guard-media"; // to media.js, in the page's own world
  const inFrame = window !== window.top; // an embedded player: its media stops, the card is the page's
  let isBlocked = false;
  let currentKey = "";
  // Check-ins answered here, so a heartbeat already in flight can't bring one back
  const answeredCheckins = new Set();

  // Extensions may look into closed shadow roots, where some sites keep their player
  function shadowOf(el) {
    try {
      if (el.openOrClosedShadowRoot !== undefined) return el.openOrClosedShadowRoot;
      return api.dom ? api.dom.openOrClosedShadowRoot(el) : el.shadowRoot;
    } catch {
      return el.shadowRoot;
    }
  }

  function pauseIn(root) {
    root.querySelectorAll("*").forEach((el) => {
      if (el instanceof HTMLMediaElement) {
        if (!el.paused) el.pause();
      } else {
        const shadow = shadowOf(el);
        if (shadow) pauseIn(shadow);
      }
    });
  }

  function pauseAllMedia() {
    pauseIn(document);
    document.dispatchEvent(new CustomEvent(MEDIA_EVENT, { detail: "blocked" }));
  }

  function releaseMedia() {
    isBlocked = false;
    document.dispatchEvent(new CustomEvent(MEDIA_EVENT, { detail: "allowed" }));
  }

  function onMediaPlay(e) {
    if (!isBlocked) return;
    const el = e.target;
    if (el && typeof el.pause === "function") {
      try {
        el.pause();
      } catch {
        // Ignore.
      }
    }
  }

  document.addEventListener("play", onMediaPlay, true);

  function removeCard() {
    if (isBlocked) releaseMedia();
    currentKey = "";
    const existing = document.getElementById(HOST_ID);
    if (existing) existing.remove();
  }

  const el = (tag, attrs = {}, text) => {
    const node = document.createElement(tag);
    for (const [k, v] of Object.entries(attrs)) node.setAttribute(k, v);
    if (text != null) node.textContent = text;
    return node;
  };

  const svgEl = (tag, attrs) => {
    const node = document.createElementNS(SVG_NS, tag);
    for (const [k, v] of Object.entries(attrs)) node.setAttribute(k, v);
    return node;
  };

  // Hourglass for a check-in, a "no entry" circle for a block (the desktop card's icons)
  function makeIcon(checkin) {
    const svg = svgEl("svg", {
      width: "22", height: "22", viewBox: "0 0 24 24", fill: "none", stroke: "currentColor",
      "stroke-width": "1.8", "stroke-linecap": "round", "stroke-linejoin": "round", "aria-hidden": "true"
    });
    if (checkin) {
      svg.append(svgEl("path", {
        d: "M6 3h12M6 21h12M7 3v2.5c0 2.2 2 3.6 5 6.5 3-2.9 5-4.3 5-6.5V3M7 21v-2.5c0-2.2 2-3.6 5-6.5 3 2.9 5 4.3 5 6.5V21"
      }));
    } else {
      svg.append(svgEl("circle", { cx: "12", cy: "12", r: "8.5" }), svgEl("path", { d: "M6 6l12 12" }));
    }
    return svg;
  }

  // One segment per check-in interval; a single bar when there are none (or too many to read)
  function makeMeter(state) {
    const limit = Math.max(1, Number(state.meterLimitSec) || 0);
    const used = Math.min(limit, Math.max(0, Number(state.meterUsedSec) || 0));
    let step = Number(state.meterStepSec) > 0 ? Number(state.meterStepSec) : limit;
    if (Math.ceil(limit / step) > 24) step = limit;
    const meter = el("div", { class: "meter", role: "img",
      "aria-label": `${Math.floor(used / 60)} of ${Math.floor(limit / 60)} minutes used` });
    for (let s0 = 0; s0 < limit; s0 += step) {
      const s1 = Math.min(limit, s0 + step);
      const seg = el("div", { class: "seg" });
      seg.style.flexGrow = String(s1 - s0);
      const fill = el("div", { class: "fill" });
      fill.style.width = `${Math.min(1, Math.max(0, (used - s0) / (s1 - s0))) * 100}%`;
      seg.append(fill);
      meter.append(seg);
    }
    return meter;
  }

  const STYLE = `
    @keyframes lucentBackdropIn { from { opacity: 0; } to { opacity: 1; } }
    @keyframes lucentCardIn {
      0% { opacity: 0; transform: translateY(-16px) scale(0.90); }
      65% { opacity: 1; transform: translateY(2px) scale(1.012); }
      100% { opacity: 1; transform: translateY(0) scale(1); }
    }
    @media (prefers-reduced-motion: reduce) {
      .backdrop, .card { animation: none !important; }
    }
    .backdrop {
      position: fixed; inset: 0; display: flex; align-items: center; justify-content: center;
      background: rgba(6, 13, 26, 0.56);
      backdrop-filter: blur(32px) saturate(0.82);
      -webkit-backdrop-filter: blur(32px) saturate(0.82);
      animation: lucentBackdropIn 140ms cubic-bezier(0.2, 0.8, 0.2, 1) forwards;
      font-family: "Segoe UI", system-ui, -apple-system, sans-serif;
      box-sizing: border-box;
    }
    .card {
      width: 468px; max-width: calc(100vw - 32px); box-sizing: border-box;
      background: rgba(14, 24, 42, 0.96);
      border: 1.2px solid rgba(164, 206, 255, 0.36);
      border-radius: 14px;
      box-shadow: 0 24px 64px rgba(2, 6, 14, 0.62);
      color: rgba(246, 251, 255, 0.97);
      overflow: hidden;
      animation: lucentCardIn 340ms cubic-bezier(0.22, 1, 0.36, 1) forwards;
    }
    .body { padding: 22px; display: flex; flex-direction: column; gap: 18px; }
    .header { display: flex; gap: 14px; align-items: flex-start; }
    .icon {
      flex: none; width: 40px; height: 40px; border-radius: 10px;
      display: flex; align-items: center; justify-content: center;
      background: rgba(244, 108, 138, 0.14); color: rgba(255, 146, 168, 0.96);
    }
    .checkin .icon { background: rgba(255, 210, 122, 0.12); color: rgba(255, 210, 122, 0.96); }
    .text { flex: 1 1 auto; min-width: 0; display: flex; flex-direction: column; gap: 2px; }
    .titleRow { display: flex; align-items: baseline; justify-content: space-between; gap: 12px; }
    .title {
      margin: 0; font-size: 20px; font-weight: 600; line-height: 26px;
      white-space: nowrap; overflow: hidden; text-overflow: ellipsis;
    }
    .meta { flex: none; font-size: 13.5px; font-weight: 600; color: rgba(188, 214, 242, 0.90); }
    .message { margin: 0; font-size: 13.5px; line-height: 20px; color: rgba(188, 214, 242, 0.84); }
    .meter { display: flex; gap: 4px; }
    .seg { flex: 1 1 0; height: 6px; border-radius: 3px; background: rgba(255, 255, 255, 0.09); overflow: hidden; }
    .fill { height: 100%; border-radius: 3px; background: rgba(255, 146, 168, 0.96); }
    .checkin .fill { background: rgba(255, 210, 122, 0.96); }
    .footer {
      display: flex; align-items: center; justify-content: flex-end; gap: 8px;
      padding: 13px 22px; border-top: 1px solid rgba(164, 206, 255, 0.14);
    }
    button {
      font-family: "Segoe UI", system-ui, -apple-system, sans-serif;
      font-size: 13px; font-weight: 600; height: 34px; min-width: 96px; padding: 0 18px;
      border-radius: 8px; border: 1px solid rgba(164, 206, 255, 0.24);
      background: rgba(34, 52, 80, 0.72); color: rgba(246, 251, 255, 0.97);
      cursor: default; transition: background 120ms ease;
    }
    button:hover { background: rgba(54, 78, 114, 0.88); }
    button:focus-visible { outline: 2px solid rgba(130, 212, 255, 0.92); outline-offset: 1px; }
    button.primary { background: rgba(52, 128, 218, 0.92); border-color: rgba(164, 218, 255, 0.55); }
    button.primary:hover { background: rgba(74, 152, 238, 0.96); }
  `;

  function renderCard(state) {
    const checkin = Boolean(state.checkin);
    const key = JSON.stringify([checkin, state.title, state.meta, state.message, state.meterUsedSec,
      state.meterLimitSec, state.meterStepSec, state.appealEnabled, state.mark]);
    if (checkin && isBlocked) releaseMedia();
    isBlocked = !checkin;
    if (!checkin) pauseAllMedia(); // a check-in pauses only Lucent's timer: the tab keeps playing

    let host = document.getElementById(HOST_ID);
    if (host && key === currentKey) return; // a heartbeat with nothing new: keep focus and skip the entrance
    currentKey = key;
    if (!host) {
      host = document.createElement("div");
      host.id = HOST_ID;
      host.style.cssText =
        "position:fixed;inset:0;z-index:2147483647;pointer-events:auto;margin:0;padding:0;";
      const shadow = host.attachShadow({ mode: "closed" });
      host.__lucentShadow = shadow;
      (document.documentElement || document.body).appendChild(host);
    }
    const shadow = host.__lucentShadow;
    if (!shadow) return;

    const title = state.title || state.target || window.location.hostname || "Blocked site";
    const message = state.message || "Blocked by Lucent Guard.";

    const style = el("style");
    style.textContent = STYLE;

    const icon = el("div", { class: "icon" });
    icon.append(makeIcon(checkin));
    const titleRow = el("div", { class: "titleRow" });
    titleRow.append(el("h1", { class: "title" }, title));
    if (state.meta) titleRow.append(el("span", { class: "meta" }, state.meta));
    const text = el("div", { class: "text" });
    text.append(titleRow, el("p", { class: "message" }, message));
    const header = el("div", { class: "header" });
    header.append(icon, text);

    const body = el("div", { class: "body" });
    body.append(header);
    if (Number(state.meterLimitSec) > 0) body.append(makeMeter(state));

    const footer = el("div", { class: "footer" });
    const button = (label, primary, onClick) => {
      const b = el("button", primary ? { class: "primary" } : {}, label);
      b.addEventListener("click", onClick);
      footer.append(b);
      return b;
    };

    let primaryBtn;
    let onEscape = null;
    if (checkin) {
      const answer = (choice) => {
        answeredCheckins.add(`${state.serviceId}:${state.mark}`);
        api.runtime.sendMessage({ type: "LUCENT_CHECKIN", choice, serviceId: state.serviceId || "", mark: state.mark || 0 });
        removeCard();
      };
      primaryBtn = button("Close Tab", true, () => answer("close"));
      button("Keep Using", false, () => answer("keep"));
      onEscape = () => answer("keep");
    } else {
      primaryBtn = button("Close Tab", true, () => api.runtime.sendMessage({ type: "LUCENT_CLOSE_TAB" }));
      if (state.appealEnabled !== false) {
        button("Appeal\u2026", false, () => {
          api.runtime.sendMessage({
            type: "LUCENT_APPEAL",
            context: state.context || "general",
            cacheTarget: state.cacheTarget || "",
            url: state.url || window.location.href || "",
            domain: state.domain || window.location.hostname || "",
            windowTitle: state.windowTitle || document.title || "",
            target: state.target || title,
            taskId: state.taskId || ""
          });
        });
      }
      button("Emergency Exit\u2026", false, () => api.runtime.sendMessage({ type: "LUCENT_EMERGENCY_EXIT" }));
    }

    const card = el("div", { class: checkin ? "card checkin" : "card" });
    card.append(body, footer);

    const backdrop = el("div", { class: "backdrop", role: "dialog", "aria-modal": "true", "aria-label": title });
    backdrop.append(card);
    if (onEscape) {
      backdrop.addEventListener("keydown", (e) => {
        if (e.key === "Escape") {
          e.preventDefault();
          e.stopPropagation();
          onEscape();
        }
      });
    }

    shadow.replaceChildren(style, backdrop);
    try {
      primaryBtn.focus({ preventScroll: true });
    } catch {
      // Ignore.
    }
  }

  // Keeps limits and Lucent's activity current while the page is in view (see the alarm in background.js)
  if (!inFrame && !window.__lucentTick) {
    window.__lucentTick = setInterval(() => {
      if (document.visibilityState !== "visible") return;
      try {
        const sent = api.runtime.sendMessage({ type: "LUCENT_TICK" });
        if (sent && sent.catch) sent.catch(() => {});
      } catch {
        clearInterval(window.__lucentTick); // the extension was reloaded or removed
      }
    }, 5000);
  }

  api.runtime.onMessage.addListener((msg) => {
    if (!msg || msg.type !== "LUCENT_GUARD_STATE") return;
    if (inFrame) {
      if (msg.blocked) {
        isBlocked = true;
        pauseAllMedia();
      } else if (isBlocked) {
        releaseMedia();
      }
      return;
    }
    if (msg.blocked) {
      renderCard(msg);
    } else if (msg.checkin && !answeredCheckins.has(`${msg.serviceId}:${msg.mark}`)) {
      renderCard(msg);
    } else {
      removeCard();
    }
  });
})();
