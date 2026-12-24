function pick(list) {
  if (panel || modalOpen) return;
  for (const f of list) {
    const slot = nextSlot++;
    files.set(slot, f);
    call("ui_pick", slot, f.name, f.size);
  }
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
