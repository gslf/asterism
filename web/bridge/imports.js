/* ---------------- what C can ask for (wasm imports) ---------------- */

let unlocking = false;   // another computer: the agent asks for its remote key
function unlock() {
  if (unlocking) return;
  unlocking = true;
  const key = prompt("Key");
  if (key === null) { unlocking = false; return; }
  fetch("/api/login", { method: "POST", body: JSON.stringify({ key }), headers: { "Content-Type": "application/json" } })
    .then(() => location.reload());
}

function deliver(req, status, body) {
  if (status === 401) unlock();
  call("ui_fetched", req, status, body);
}

const env = {
  exp: Math.exp,
  js_render: (ip, il, hp, hl, append) => render(text(ip, il), text(hp, hl), append),
  js_fetch(req, mp, ml, up, ul, bp, bl) {
    const opt = { method: text(mp, ml) };
    if (bl) { opt.body = text(bp, bl); opt.headers = { "Content-Type": "application/json" }; }
    fetch(text(up, ul), opt).then((r) => r.text().then((t) => deliver(req, r.status, t))).catch(() => deliver(req, 0, ""));
  },
  js_upload(req, up, ul, slot) {
    fetch(text(up, ul), { method: "POST", body: files.get(slot) })
      .then((r) => r.text().then((t) => deliver(req, r.status, t))).catch(() => deliver(req, 0, ""));
    files.delete(slot);
  },
  js_sse(up, ul) {
    if (stream) stream.close();
    stream = null;
    if (!ul) return;
    const s = (stream = new EventSource(text(up, ul)));
    s.onmessage = (e) => call("ui_event", e.data);
    s.onerror = () => { if (stream === s) { s.close(); stream = null; W.ui_sse_lost(); } };
  },
  js_timer: (id, ms) => setTimeout(() => W.ui_timer(id), ms),
  js_now: () => Date.now(),
  js_tz: () => -new Date().getTimezoneOffset(),
  js_do(op, ol, ap, al) {
    const a = text(ap, al);
    switch (text(op, ol)) {
      case "stopped":
      case "restart": {
        stream?.close();
        const dialog = document.createElement("dialog");
        document.body.append(dialog);
        dialog.showModal();
        dialog.oncancel = (e) => e.preventDefault();
        if (text(op, ol) === "stopped") {
          dialog.textContent = "Asterism is shutting down. You can close this tab.";
          break;
        }
        dialog.textContent = "Restarting Asterism…";
        const until = Date.now() + 120000;
        const reconnect = async () => {
          try {
            const response = await fetch("/health", { cache: "no-store", signal: AbortSignal.timeout(3000) });
            const info = await response.json();
            if (info.app === "asterism" && info.pid && String(info.pid) !== a) {
              location.reload();
              return;
            }
          } catch { /* The listener is closed briefly during restart. */ }
          if (Date.now() < until) setTimeout(reconnect, 750);
          else dialog.textContent = "Still offline. Reopen Asterism from the desktop shortcut.";
        };
        setTimeout(reconnect, 750);
        break;
      }
      case "focus": { const el = document.querySelector(a); if (el) setTimeout(() => el.focus(), 0); break; }
      case "clear": { const el = document.querySelector(a); if (el) { el.value = ""; size(); } break; }
      case "fill": { const el = $("input"); if (el) { el.value = a; size(); setTimeout(() => el.focus(), 0); } break; }
      case "bottom": toBottom = true; break;
      case "reveal": reveal = a; break;
      case "panel": showPanel(a); break;
      case "forget": toggled.clear(); files.clear(); break;
      case "copy": navigator.clipboard?.writeText(a); break;
      case "pick": $("picker").click(); break;
      case "theme": theme(a); break;
      case "save": { const i = a.indexOf("="); save(a.slice(0, i), a.slice(i + 1)); break; }
    }
  },
  js_load(kp, kl) { const v = load(text(kp, kl)); return v === null ? 0 : cstr(v); },
  js_confirm: (tp, tl) => (confirm(text(tp, tl)) ? 1 : 0),
};
