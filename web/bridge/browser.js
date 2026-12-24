// ⁂ asterism web UI bridge. The C program (app.wasm, sources in web/ui) owns the state and writes the HTML; this
// file only carries things between it and the browser: HTML into regions of the page, clicks and form fields,
// requests, the event stream, timers, picked files and a few saved preferences.
"use strict";

const enc = new TextEncoder(), dec = new TextDecoder();
let W = null;                 // the wasm exports
const files = new Map();      // files waiting for their session to be created
let nextSlot = 0;
let stream = null;

const $ = (id) => document.getElementById(id);
const save = (k, v) => { try { localStorage.setItem("asterism." + k, v); } catch {} };
const load = (k) => { try { return localStorage.getItem("asterism." + k); } catch { return null; } };

// the theme first, before anything is drawn
const systemTheme = matchMedia("(prefers-color-scheme: dark)");
function theme(t) {
  document.documentElement.dataset.theme = t === "light" || t === "dark" ? t : systemTheme.matches ? "dark" : "light";
}
systemTheme.onchange = () => theme(load("theme"));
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
  if (!W) return;
  const ps = args.map((a) => (typeof a === "string" ? cstr(a) : a));
  try { W[fn](...ps); } finally { args.forEach((a, i) => typeof a === "string" && W.ui_free(ps[i])); }
}
