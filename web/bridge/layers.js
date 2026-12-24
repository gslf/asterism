/* ---------------- layers and focus ---------------- */

const mobile = matchMedia("(max-width: 760px)");
let drawerOpen = false, modalOpen = false, modalTrigger = null, panel = "", panelFocus = false;
let category = "model";

function drawer(open) {
  const wasOpen = drawerOpen;
  drawerOpen = open && mobile.matches;
  $("app").classList.toggle("drawer-open", drawerOpen);
  $("side-open").setAttribute("aria-expanded", drawerOpen);
  $("sidebar").inert = mobile.matches && !drawerOpen;
  document.querySelector("main").inert = drawerOpen;
  if (drawerOpen) $("side-close").focus();
  else if (wasOpen && mobile.matches) $("side-open").focus();
}
mobile.addEventListener("change", () => drawer(false));
drawer(false);
$("side-open").onclick = () => drawer(true);
$("side-close").onclick = $("scrim").onclick = () => drawer(false);

function resetSearch(focus) {
  clearTimeout(finding);
  if ($("find").value) {
    $("find").value = "";
    $("sidebar").classList.remove("searching");
    if (W) call("ui_action", "search", "", "{}");
  }
  if (focus) $("find").focus();
}
$("clear-search").onclick = () => resetSearch(true);
if (/Mac|iPhone|iPad/.test(navigator.platform)) $("shortcut").textContent = "⌘ K";

function setCategory(name) {
  category = name;
  for (const button of $("groups").children)
    button.setAttribute("aria-pressed", button.dataset.group === name);
  for (const group of $("panel-content").querySelectorAll("[data-category]"))
    group.hidden = group.dataset.category !== name;
}
$("groups").onclick = (e) => {
  if (!e.target.dataset.group) return;
  setCategory(e.target.dataset.group);
  $("panel-content").scrollTop = 0;
};

function showPanel(name) {
  if (panel === name) return;
  const previous = panel;
  panel = name;
  const layer = $("layer");
  $("workspace").inert = !!panel;
  layer.classList.toggle("open", !!panel);
  for (const button of $("tools").children) {
    button.setAttribute("aria-expanded", button.dataset.v === panel);
    if (!panel && button.dataset.v === previous && !modalOpen && $("layer").contains(document.activeElement))
      button.focus({preventScroll:true});
  }
  layer.inert = !panel;
  if (panel) {
    if (previous && !matchMedia("(prefers-reduced-motion: reduce)").matches)
      $("panel-content").animate([{opacity:.55}, {opacity:1}], {duration:150});
    $("panel-content").replaceChildren();
    layer.dataset.tool = panel;
    $("panel-content").scrollTop = 0;
    panelFocus = true;
  } else {
    // Drop old forms and potentially large diagnostics after the exit transition.
    setTimeout(() => { if (!panel) $("panel-content").replaceChildren(); }, 180);
  }
}
$("layer").onclick = (e) => {
  if (e.target === $("layer")) call("ui_action", "close", "", "{}");
};

function syncLayers() {
  const hasModal = !!$("modal").firstElementChild;
  if (hasModal !== modalOpen) {
    modalOpen = hasModal;
    if (modalOpen) modalTrigger = document.activeElement;
    $("app").inert = modalOpen;
    $("toasts").inert = modalOpen;
    if (modalOpen) $("modal").querySelector("button, input, select")?.focus();
    else if (modalTrigger?.isConnected) modalTrigger.focus({preventScroll:true});
    else (panel ? $("panel-close") : $("input"))?.focus({preventScroll:true});
  }
  if (panelFocus) {
    if (panel && !modalOpen) $("panel-close").focus({preventScroll:true});
    panelFocus = false;
  }
}
