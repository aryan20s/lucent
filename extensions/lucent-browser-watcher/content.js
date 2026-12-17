(() => {
  const api = typeof browser !== "undefined" ? browser : chrome;
  const HOST_ID = "lucent-guard-shield-root";
  let isBlocked = false;
  let currentState = null;

  function pauseAllMedia() {
    document.querySelectorAll("video, audio").forEach((el) => {
      try {
        if (!el.paused) el.pause();
      } catch {
        // Ignore cross-origin media errors.
      }
    });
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

  function removeShield() {
    isBlocked = false;
    currentState = null;
    const existing = document.getElementById(HOST_ID);
    if (existing) existing.remove();
  }

  function renderShield(state) {
    isBlocked = true;
    currentState = state;
    pauseAllMedia();

    let host = document.getElementById(HOST_ID);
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

    const badge = state.badge || "Blocked";
    const target = state.target || window.location.hostname || "Blocked Site";
    const reason = state.reason || "Blocked by Lucent Guard.";
    const appealEnabled = state.appealEnabled !== false;

    const el = (tag, attrs = {}, text) => {
      const node = document.createElement(tag);
      for (const [k, v] of Object.entries(attrs)) node.setAttribute(k, v);
      if (text != null) node.textContent = text;
      return node;
    };

    const style = el("style");
    style.textContent = `
        @keyframes lucentBackdropIn {
          from { opacity: 0; }
          to { opacity: 1; }
        }
        @keyframes lucentCardIn {
          0% { opacity: 0; transform: translateY(-16px) scale(0.90); }
          65% { opacity: 1; transform: translateY(2px) scale(1.012); }
          100% { opacity: 1; transform: translateY(0) scale(1); }
        }
        .backdrop {
          position: fixed;
          inset: 0;
          display: flex;
          align-items: center;
          justify-content: center;
          background: rgba(6, 13, 26, 0.56);
          backdrop-filter: blur(32px) saturate(0.82);
          -webkit-backdrop-filter: blur(32px) saturate(0.82);
          animation: lucentBackdropIn 140ms cubic-bezier(0.2, 0.8, 0.2, 1) forwards;
          font-family: "Segoe UI", system-ui, -apple-system, sans-serif;
          box-sizing: border-box;
        }
        .card {
          width: 468px;
          max-width: calc(100vw - 32px);
          background: rgba(14, 24, 42, 0.96);
          border: 1.2px solid rgba(164, 206, 255, 0.36);
          border-radius: 14px;
          box-shadow: 0 24px 64px rgba(2, 6, 14, 0.62);
          color: rgba(246, 251, 255, 0.97);
          overflow: hidden;
          animation: lucentCardIn 340ms cubic-bezier(0.22, 1, 0.36, 1) forwards;
        }
        .body {
          padding: 20px 22px 18px;
        }
        .badges {
          display: flex;
          gap: 8px;
          align-items: center;
          margin-bottom: 12px;
        }
        .pill {
          display: inline-flex;
          align-items: center;
          height: 22px;
          padding: 0 11px;
          border-radius: 11px;
          font-size: 11.5px;
          font-weight: 600;
          background: rgba(244, 108, 138, 0.18);
          color: rgba(255, 146, 168, 0.96);
        }
        .pill-muted {
          background: rgba(164, 206, 255, 0.12);
          color: rgba(188, 214, 242, 0.86);
        }
        .title {
          font-size: 21px;
          font-weight: 600;
          line-height: 1.3;
          margin: 0 0 8px;
          color: rgba(246, 251, 255, 0.97);
        }
        .reason {
          font-size: 13.5px;
          line-height: 1.45;
          margin: 0;
          color: rgba(188, 214, 242, 0.84);
        }
        .footer {
          display: flex;
          align-items: center;
          justify-content: flex-end;
          gap: 8px;
          padding: 12px 20px 14px;
          border-top: 1px solid rgba(164, 206, 255, 0.14);
        }
        button {
          font-family: "Segoe UI", system-ui, -apple-system, sans-serif;
          font-size: 13px;
          font-weight: 600;
          height: 34px;
          padding: 0 16px;
          border-radius: 8px;
          border: 1px solid rgba(164, 206, 255, 0.24);
          background: rgba(34, 52, 80, 0.72);
          color: rgba(246, 251, 255, 0.97);
          cursor: default;
          transition: background 120ms ease;
        }
        button:hover {
          background: rgba(54, 78, 114, 0.88);
        }
        button:focus-visible {
          outline: 2px solid rgba(130, 212, 255, 0.92);
          outline-offset: 1px;
        }
        button.primary {
          background: rgba(52, 128, 218, 0.92);
          border-color: rgba(164, 218, 255, 0.55);
        }
        button.primary:hover {
          background: rgba(74, 152, 238, 0.96);
        }
    `;

    const badges = el("div", { class: "badges" });
    badges.append(el("span", { class: "pill" }, badge), el("span", { class: "pill pill-muted" }, "Tab muted"));

    const body = el("div", { class: "body" });
    body.append(badges, el("h1", { class: "title" }, target), el("p", { class: "reason" }, reason));

    const closeBtn = el("button", { class: "primary" }, "Close Tab");
    const appealBtn = appealEnabled ? el("button", {}, "Appeal…") : null;
    const exitBtn = el("button", {}, "Emergency Exit…");

    const footer = el("div", { class: "footer" });
    footer.append(closeBtn);
    if (appealBtn) footer.append(appealBtn);
    footer.append(exitBtn);

    const card = el("div", { class: "card" });
    card.append(body, footer);

    const backdrop = el("div", { class: "backdrop", role: "dialog", "aria-modal": "true" });
    backdrop.append(card);

    shadow.replaceChildren(style, backdrop);

    closeBtn.addEventListener("click", () => {
      api.runtime.sendMessage({ type: "LUCENT_CLOSE_TAB" });
    });

    if (appealBtn) {
      appealBtn.addEventListener("click", () => {
        api.runtime.sendMessage({
          type: "LUCENT_APPEAL",
          context: state.context || "general",
          cacheTarget: state.cacheTarget || "",
          url: state.url || window.location.href || "",
          domain: state.domain || window.location.hostname || "",
          windowTitle: state.windowTitle || document.title || "",
          target: target,
          taskId: state.taskId || ""
        });
      });
    }

    exitBtn.addEventListener("click", () => {
      api.runtime.sendMessage({ type: "LUCENT_EMERGENCY_EXIT" });
    });
  }

  api.runtime.onMessage.addListener((msg) => {
    if (!msg || msg.type !== "LUCENT_GUARD_STATE") return;
    if (msg.blocked) {
      renderShield(msg);
    } else {
      removeShield();
    }
  });
})();
