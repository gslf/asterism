/* ---------------- drawing ----------------
 * HTML for a region is set at the next frame; a newer HTML for the same region replaces what was queued for it.
 * A redraw keeps what the user did on the page:
 * - <details> they opened or closed stay so (by their data-k), and open ones stay open;
 * - boxes that scroll (data-s) keep their position; one at its end, or new with data-end, shows its end, so a text
 *   being written stays in view until the user scrolls up to read; data-to names a part to show instead (a CSS
 *   selector), e.g. the step of a plan in progress;
 * - only the conversation follows new content at the bottom. */

let queue = [], frame = 0, toBottom = false, reveal = "";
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
  const body = $("body"), composer = $("composer");
  const threadChange = queue.some(o => o.id === "view" || o.id === "hist");
  const messageChange = threadChange || queue.some(o => o.id === "live" || o.id === "plan" || /^m\d+$/.test(o.id));
  const stick = toBottom || (messageChange && body.scrollHeight - body.scrollTop - body.clientHeight < 24);
  const wasCentered = threadChange && $("welcome").offsetHeight > 0;
  const before = wasCentered && composer.getBoundingClientRect().top;
  for (const o of queue) {
    const el = $(o.id);
    if (!el) continue;
    if (o.append) { el.insertAdjacentHTML("beforeend", o.html); continue; }
    const open = new Set([...el.querySelectorAll("details[data-k][open]")].map((d) => d.dataset.k));
    const scroll = new Map();   // data-s -> scrollTop, or -1 at the end
    for (const b of el.querySelectorAll("[data-s]"))
      scroll.set(b.dataset.s, b.scrollHeight - b.scrollTop - b.clientHeight < 4 ? -1 : b.scrollTop);
    const focus = o.id === "side" && el.contains(document.activeElement) ? document.activeElement.dataset : null;
    el.innerHTML = o.html;
    if (focus?.a) {
      const match = [...el.querySelectorAll("button")].find(b => b.dataset.a === focus.a && b.dataset.v === focus.v);
      match?.focus({preventScroll:true});
    }
    if (o.id === "panel-content" && panel === "settings") setCategory(category);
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
  if (queue.some(o => o.id === "composer")) size();
  queue = [];
  if (wasCentered && !panel && !$("welcome").offsetHeight && !matchMedia("(prefers-reduced-motion: reduce)").matches) {
    // Animate the first send without moving the actual input or changing its focus.
    const delta = before - composer.getBoundingClientRect().top;
    composer.animate([{transform:"translateY(" + delta + "px)"}, {transform:"translateY(0)"}],
                     {duration:280, easing:"cubic-bezier(.2,.75,.22,1)"});
  }
  const shown = reveal && $(reveal);   // a message to show: in the middle, marked for a moment
  if (shown) {
    shown.scrollIntoView({ block: "center" });
    shown.classList.add("found");
    setTimeout(() => shown.classList.remove("found"), 2500);
  } else if (stick && $("hist")) body.scrollTop = body.scrollHeight;
  if (shown || !reveal) reveal = "";
  toBottom = false;
  syncLayers();
  const f = document.querySelector("[data-focus]");
  if (f) { f.removeAttribute("data-focus"); f.focus(); }
}
