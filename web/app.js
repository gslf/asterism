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
 * Open <details> keep open across a redraw (by their data-k), and the page sticks to the bottom if it was there. */

let queue = [], frame = 0, toBottom = false, toTop = false;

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
    el.innerHTML = o.html;
    for (const d of el.querySelectorAll("details[data-k]")) if (open.has(d.dataset.k)) d.open = true;
  }
  queue = [];
  if (toTop) body.scrollTop = 0;
  else if (stick) body.scrollTop = body.scrollHeight;
  toBottom = toTop = false;
  const f = document.querySelector("[data-focus]");
  if (f) { f.removeAttribute("data-focus"); f.focus(); }
  size();
}

/* ---------------- what C can ask for (wasm imports) ---------------- */

function deliver(req, status, body) { call("ui_fetched", req, status, body); }

const env = {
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
      case "focus": { const el = document.querySelector(a); if (el) setTimeout(() => el.focus(), 0); break; }
      case "clear": { const el = document.querySelector(a); if (el) { el.value = ""; size(); } break; }
      case "bottom": toBottom = true; break;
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
  if (!el || el.tagName === "SELECT" || el.tagName === "INPUT") return;
  if (el.dataset.a === "noop") return;   // a click inside a dialog stays there
  e.preventDefault();
  act(el);
});

document.addEventListener("change", (e) => {
  const el = e.target;
  if (el.matches("select[data-a]")) act(el, el.value);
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
document.addEventListener("input", (e) => { if (e.target.id === "input") size(); });

function pick(list) {
  for (const f of list) { files.push(f); call("ui_pick", files.length - 1, f.name, f.size); }
}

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
