// Runs in the page's own world, in every frame: players a site keeps out of the page (new Audio(), Web Audio)
// cannot be found from content.js, so they are noted when they play. content.js says when the tab is blocked.
(() => {
  const EVENT = "lucent-guard-media";
  const MARK = Symbol.for("lucent.media");
  if (window[MARK]) return;
  Object.defineProperty(window, MARK, { value: true });

  const players = new Set(); // WeakRefs: noting a player must not keep it alive
  const contexts = new Set();
  const suspended = new Set();
  let blocked = false;

  const note = (set, item) => {
    for (const ref of set) {
      const kept = ref.deref();
      if (kept === item) return;
      if (!kept) set.delete(ref);
    }
    set.add(new WeakRef(item));
  };

  const each = (set, fn) => {
    for (const ref of set) {
      const item = ref.deref();
      if (!item) continue;
      try {
        fn(item);
      } catch {
        // One broken player must not keep the others playing.
      }
    }
  };

  const suspend = (ctx) => {
    if (ctx.state !== "running" || typeof ctx.suspend !== "function") return;
    note(suspended, ctx);
    ctx.suspend().catch(() => {});
  };

  const stopAll = () => {
    each(players, (el) => { if (!el.paused) el.pause(); });
    each(contexts, suspend);
  };

  const play = HTMLMediaElement.prototype.play;
  HTMLMediaElement.prototype.play = function (...args) {
    note(players, this);
    const started = play.apply(this, args);
    if (blocked) this.pause();
    return started;
  };

  if (typeof AudioNode !== "undefined") {
    const connect = AudioNode.prototype.connect;
    AudioNode.prototype.connect = function (...args) {
      note(contexts, this.context);
      if (blocked) suspend(this.context);
      return connect.apply(this, args);
    };
  }

  document.addEventListener(EVENT, (e) => {
    const now = e.detail === "blocked";
    if (now) {
      blocked = true;
      stopAll();
    } else if (blocked) {
      // Players stay paused, to be started by hand. A page cannot see its sound engine was stopped, so that resumes.
      blocked = false;
      each(suspended, (ctx) => { if (ctx.state === "suspended") ctx.resume().catch(() => {}); });
      suspended.clear();
    }
  });
})();
