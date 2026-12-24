/* ---------------- what the user does ---------------- */

function fields(form) {   // the named fields of a data-form, as JSON
  const o = {};
  for (const el of form.querySelectorAll("[name]")) o[el.name] = el.type === "checkbox" ? el.checked : el.value;
  return JSON.stringify(o);
}

function act(el, value) {
  // Opening help never needs form contents such as tokens or remote keys.
  const form = el.dataset.a === "help" ? null : el.closest("[data-form]");
  call("ui_action", el.dataset.a, value ?? el.dataset.v ?? "", form ? fields(form) : "{}");
}

document.addEventListener("click", (e) => {
  const el = e.target.closest("[data-a]");
  if (!el || el.hasAttribute("data-live") || el.tagName === "SELECT" || el.tagName === "INPUT") return;
  if (el.dataset.a === "noop") return;   // a click inside a dialog stays there
  e.preventDefault();
  if (["new", "open", "hit", "resume"].includes(el.dataset.a)) {
    resetSearch(false);
    drawer(false);
  }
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
  if (e.isComposing || !W) return;
  if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "k" && !modalOpen) {
    e.preventDefault();
    if (mobile.matches) drawer(true);
    $("find").focus();
    $("find").select();
    return;
  }
  // Only nested forms and the phone drawer are modal. The tool panel keeps
  // the conversation list and the other tools keyboard accessible.
  if (e.key === "Tab" && (modalOpen || drawerOpen)) {
    const scope = modalOpen ? $("modal") : $("sidebar");
    const items = [...scope.querySelectorAll("button, input, select, textarea, a[href], summary")]
      .filter(x => !x.disabled && x.getClientRects().length);
    if (items.length && (e.shiftKey ? el === items[0] : el === items.at(-1))) {
      e.preventDefault();
      (e.shiftKey ? items.at(-1) : items[0]).focus();
    }
    return;
  }
  if (e.key === "Escape") {
    e.preventDefault();
    if (modalOpen) call("ui_action", "close", "", "{}");
    else if (el.closest?.("#sidebar") && $("find").value) resetSearch(true);
    else if (drawerOpen) drawer(false);
    else if (panel) call("ui_action", "close", "", "{}");
    else if (el.id === "find") $("input")?.focus();
    return;
  }
  if (el.id === "find" || el.closest?.(".hit")) {
    const hits = [...$("found").querySelectorAll(".hit")];
    if (e.key === "Enter" && el.id === "find") {
      e.preventDefault();
      hits[0]?.click();
      return;
    }
    if (e.key === "ArrowDown" || e.key === "ArrowUp") {
      e.preventDefault();
      const i = hits.indexOf(el) + (e.key === "ArrowDown" ? 1 : -1);
      (i < 0 ? $("find") : hits[Math.min(i, hits.length - 1)])?.focus();
      return;
    }
  }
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
    const q = e.target.value.trim();
    $("sidebar").classList.toggle("searching", !!q);
    call("ui_action", "search", "", "{}");   // drop previous results and invalidate late responses
    $("found").replaceChildren();
    if (q) finding = setTimeout(() => call("ui_action", "search", q, "{}"), 160);
  }
});
