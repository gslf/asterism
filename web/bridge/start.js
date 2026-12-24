/* ---------------- start ---------------- */

WebAssembly.instantiateStreaming(fetch("/app.wasm"), { env })
  .then(({ instance }) => { W = instance.exports; W.ui_start(); })
  .catch((e) => { $("view").textContent = "The page could not start: " + e; });
