// ⁂ asterism web UI bridge. The C program (app.wasm, sources in web/ui) owns the state and writes the HTML; this
// file only carries things between it and the browser: HTML into regions of the page, clicks and form fields,
// requests, the event stream, timers, picked files and a few saved preferences.
"use strict";

const enc = new TextEncoder(), dec = new TextDecoder();
let W = null;                 // the wasm exports
const files = [];             // files the user picked, by slot number
let stream = null;

const $ = (id) => document.getElementById(id);
const save = (k, v) => { try { localStorage.setItem("asterism." + k, v); } catch {} };
const load = (k) => { try { return localStorage.getItem("asterism." + k); } catch { return null; } };

// the theme first, before anything is drawn
function theme(t) { if (t === "light" || t === "dark") document.documentElement.dataset.theme = t; else delete document.documentElement.dataset.theme; }
theme(load("theme"));

/* ---------------- strings between JS and C ---------------- */

const text = (p, n) => dec.decode(new Uint8Array(W.memory.buffer, p, n));

function cstr(s) {   // a NUL-terminated copy in wasm memory; the caller frees it
  const b = enc.encode(s), p = W.ui_alloc(b.length + 1), m = new Uint8Array(W.memory.buffer, p, b.length + 1);
  m.set(b);
  m[b.length] = 0;
  return p;
}

function call(fn, ...args) {   // an export, with JS strings passed as C strings
  const ps = args.map((a) => (typeof a === "string" ? cstr(a) : a));
  try { W[fn](...ps); } finally { args.forEach((a, i) => typeof a === "string" && W.ui_free(ps[i])); }
}

/* ---------------- drawing ----------------
 * HTML for a region is set at the next frame; a newer HTML for the same region replaces what was queued for it.
 * A redraw keeps what the user did on the page:
 * - <details> they opened or closed stay so (by their data-k), and open ones stay open;
 * - boxes that scroll (data-s) keep their position; one at its end, or new with data-end, shows its end, so a text
 *   being written stays in view until the user scrolls up to read; data-to names a part to show instead (a CSS
 *   selector), e.g. the step of a plan in progress;
 * - only the conversation follows new content at the bottom. */

let queue = [], frame = 0, toBottom = false, toTop = false, reveal = "";
const toggled = new Map();   // data-k -> open, for the <details> the user clicked

document.addEventListener("click", (e) => {   // capture: before the browser flips the details
  const d = e.target.closest("summary")?.parentElement;
  if (d?.dataset.k) toggled.set(d.dataset.k, !d.open);
}, true);

function render(id, html, append) {
  if (!append) queue = queue.filter((o) => o.id !== id);
  queue.push({ id, html, append });
  if (!frame) frame = requestAnimationFrame(flush);
}

function flush() {
  frame = 0;
  const body = $("body"), stick = toBottom || body.scrollHeight - body.scrollTop - body.clientHeight < 80;
  for (const o of queue) {
    const el = $(o.id);
    if (!el) continue;
    if (o.append) { el.insertAdjacentHTML("beforeend", o.html); continue; }
    const open = new Set([...el.querySelectorAll("details[data-k][open]")].map((d) => d.dataset.k));
    const scroll = new Map();   // data-s -> scrollTop, or -1 at the end
    for (const b of el.querySelectorAll("[data-s]"))
      scroll.set(b.dataset.s, b.scrollHeight - b.scrollTop - b.clientHeight < 4 ? -1 : b.scrollTop);
    el.innerHTML = o.html;
    for (const d of el.querySelectorAll("details[data-k]")) {
      const k = d.dataset.k;
      if (toggled.has(k)) d.open = toggled.get(k);
      else if (open.has(k)) d.open = true;
    }
    for (const b of el.querySelectorAll("[data-s]")) {
      const t = scroll.get(b.dataset.s);
      const to = b.dataset.to && b.querySelector(b.dataset.to);
      if (to) b.scrollTop = to.offsetTop - b.clientHeight / 3;
      else if (t === undefined ? b.hasAttribute("data-end") : t < 0) b.scrollTop = b.scrollHeight;
      else if (t) b.scrollTop = t;
    }
  }
  queue = [];
  const shown = reveal && $(reveal);   // a message to show: in the middle, marked for a moment
  if (shown) {
    shown.scrollIntoView({ block: "center" });
    shown.classList.add("found");
    setTimeout(() => shown.classList.remove("found"), 2500);
  } else if (toTop) body.scrollTop = 0;
  else if (stick && $("hist")) body.scrollTop = body.scrollHeight;
  if (shown || !reveal) reveal = "";
  toBottom = toTop = false;
  const f = document.querySelector("[data-focus]");
  if (f) { f.removeAttribute("data-focus"); f.focus(); }
  size();
}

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
    fetch(text(up, ul), { method: "POST", body: files[slot] })
      .then((r) => r.text().then((t) => deliver(req, r.status, t))).catch(() => deliver(req, 0, ""));
    files[slot] = null;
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
      case "chat": $("composer").hidden = a !== "1"; break;
      case "forget": toggled.clear(); break;
      case "copy": navigator.clipboard?.writeText(a); break;
      case "top": toTop = true; break;
      case "pick": $("picker").click(); break;
      case "theme": theme(a); break;
      case "save": { const i = a.indexOf("="); save(a.slice(0, i), a.slice(i + 1)); break; }
    }
  },
  js_load(kp, kl) { const v = load(text(kp, kl)); return v === null ? 0 : cstr(v); },
  js_confirm: (tp, tl) => (confirm(text(tp, tl)) ? 1 : 0),
};

/* ---------------- what the user does ---------------- */

function fields(form) {   // the named fields of a data-form, as JSON
  const o = {};
  for (const el of form.querySelectorAll("[name]")) o[el.name] = el.type === "checkbox" ? el.checked : el.value;
  return JSON.stringify(o);
}

function act(el, value) {
  const form = el.closest("[data-form]");
  call("ui_action", el.dataset.a, value ?? el.dataset.v ?? "", form ? fields(form) : "{}");
}

document.addEventListener("click", (e) => {
  const el = e.target.closest("[data-a]");
  if (!el || el.hasAttribute("data-live") || el.tagName === "SELECT" || el.tagName === "INPUT") return;
  if (el.dataset.a === "noop") return;   // a click inside a dialog stays there
  e.preventDefault();
  act(el);
});

document.addEventListener("change", (e) => {
  const el = e.target;
  if (el.matches("select[data-a]")) act(el, el.value);
  else if (el.matches("input[type=checkbox][data-a]")) act(el, el.checked ? "1" : "0");
  else if (el.id === "picker") { pick(el.files); el.value = ""; }
});

document.addEventListener("keydown", (e) => {
  const el = e.target;
  if (e.key === "Escape") call("ui_action", "close", "", "{}");
  if (e.key !== "Enter" || e.shiftKey || e.isComposing) return;
  if (el.id === "input") {   // the message box: Enter sends, Shift+Enter is a new line
    e.preventDefault();
    call("ui_action", "send", "", fields(el.closest("[data-form]")));
  } else if (el.tagName === "INPUT" && el.closest("[data-form]")) {
    const submit = el.closest("[data-form]").querySelector("[data-submit]");
    if (submit) { e.preventDefault(); act(submit); }
  }
});

function size() {   // the message box grows with its text
  const t = $("input");
  if (!t) return;
  t.style.height = "auto";
  t.style.height = Math.min(t.scrollHeight, 240) + "px";
}
let finding = 0;   // the search waits for a pause in the typing
let drafting = 0;  // so does reading the message ahead
function draft(ms) {
  clearTimeout(drafting);
  drafting = setTimeout(() => { const t = $("input"); if (t) call("ui_action", "draft", t.value, "{}"); }, ms);
}
document.addEventListener("input", (e) => {
  if (e.target.id === "input") { size(); draft(900); }
  const control = e.target.closest("[data-live]");
  if (control && e.target.value && e.target.validity.valid) {
    for (const other of control.querySelectorAll("input"))
      if (other !== e.target) other.value = e.target.value;
    act(control);
  }
  if (e.target.id === "find") {
    clearTimeout(finding);
    const q = e.target.value;
    finding = setTimeout(() => call("ui_action", "search", q, "{}"), 250);
  }
});

function pick(list) {
  for (const f of list) { files.push(f); call("ui_pick", files.length - 1, f.name, f.size); }
  draft(2000);   // once they are up
}

// a long paste goes with the message as a file instead of filling the box
const PASTE_MAX = 10000;   // characters
let pasted = 0;
document.addEventListener("paste", (e) => {
  if (e.target.id !== "input") return;
  const t = e.clipboardData?.getData("text/plain") || "";
  if (t.length <= PASTE_MAX) return;
  e.preventDefault();
  pick([new File([t], `pasted-${++pasted}.txt`, { type: "text/plain" })]);
});

let drag = 0;
document.addEventListener("dragenter", (e) => { if (e.dataTransfer.types.includes("Files")) { drag++; document.body.classList.add("drop"); } });
document.addEventListener("dragleave", () => { if (drag && !--drag) document.body.classList.remove("drop"); });
document.addEventListener("dragover", (e) => e.preventDefault());
document.addEventListener("drop", (e) => {
  e.preventDefault();
  drag = 0;
  document.body.classList.remove("drop");
  if (e.dataTransfer.files.length) pick(e.dataTransfer.files);
});

/* ---------------- start ---------------- */

WebAssembly.instantiateStreaming(fetch("/app.wasm"), { env })
  .then(({ instance }) => { W = instance.exports; W.ui_start(); })
  .catch((e) => { $("view").textContent = "The page could not start: " + e; });
