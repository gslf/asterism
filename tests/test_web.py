"""Real browser regression for chat → Monitor → same chat and live API settings.

Run make test-web with Chromium and ChromeDriver on PATH. Only loopback is
used. No model, persistent browser profile or user sessions are needed.
"""
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import threading
import time
from contextlib import contextmanager
from http.server import ThreadingHTTPServer
from urllib.request import Request, urlopen

from test_models import ROOT, SMALL, api, mock_backends, serve
from test_openai import Provider, free_port


class Chat(Provider):
    def do_POST(self):
        req = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert req["stream_options"]["continuous_usage_stats"]
        self.server.calls += 1
        self.send(b'data: {"choices":[{"delta":{"content":"Hello "}}],"usage":{"prompt_tokens":42,'
                  b'"completion_tokens":1}}\n\n', "text/event-stream")
        time.sleep(.15)
        self.wfile.write(b'data: {"choices":[{"delta":{"content":"world"}}],"usage":{"prompt_tokens":42,'
                         b'"completion_tokens":2}}\n\n')
        if self.server.calls == 1:
            self.server.resume.wait(20)
        self.wfile.write(b'data: {"choices":[{"delta":{},"finish_reason":"stop"}]}\n\ndata: [DONE]\n\n')


@contextmanager
def browser():
    url = f"http://127.0.0.1:{free_port()}"
    def command(path, body=None, method=None):
        data = json.dumps(body).encode() if body is not None else None
        req = Request(url + path, data, {"Content-Type": "application/json"}, method=method)
        with urlopen(req, timeout=20) as res:
            return json.load(res)["value"]

    proc = subprocess.Popen(["chromedriver", "--port=" + url.split(":")[-1]], stdout=subprocess.DEVNULL)
    try:
        for _ in range(50):
            try:
                if command("/status")["ready"]:
                    break
            except OSError:
                time.sleep(.1)
        options = {"binary": shutil.which("chromium"), "args": [
            "--headless=new", "--disable-background-networking", "--disable-sync", "--no-first-run",
            "--window-size=1280,920",
        ]}
        init = command("/session", {"capabilities": {"alwaysMatch": {"goog:chromeOptions": options}}})
        url += "/session/" + init["sessionId"]
        try:
            yield command
        finally:
            command("", method="DELETE")
    finally:
        proc.terminate()
        proc.wait(timeout=10)


def check(url, provider):
    with browser() as command:
        def js(script, *args):
            return command("/execute/sync", {"script": script, "args": args})

        def wait(expr):
            for _ in range(100):
                if js("return " + expr):
                    return
                time.sleep(.1)
            raise AssertionError((expr, js("return document.body.innerText.slice(-400)")))

        def click(selector):
            js("document.querySelector(arguments[0]).click()", selector)

        def key(name):
            js('document.activeElement.dispatchEvent(new KeyboardEvent("keydown",{key:arguments[0],bubbles:true}))', name)

        def help_for(topic, text, escape=True):
            selector = f'.help[data-v="{topic}"]'
            wait(f"document.querySelector('{selector}')?.offsetWidth > 0")
            js('document.querySelector(arguments[0]).focus()', selector)
            click(selector)
            wait('document.querySelector("#app").inert && !!document.activeElement.closest(".help-dialog")')
            assert js('return document.querySelector(".help-dialog").innerText.includes(arguments[0])', text)
            assert js('const d=document.querySelector(".help-dialog");return d.scrollWidth <= d.clientWidth && d.offsetHeight <= innerHeight')
            if escape:
                key("Escape")
            else:
                click('.help-dialog [aria-label="Close help"]')
            wait('!document.querySelector("#app").inert')
            assert js('return document.activeElement.matches(arguments[0])', selector)

        def search(query):
            js('document.dispatchEvent(new KeyboardEvent("keydown", {key:"k", ctrlKey:true, bubbles:true}))')
            assert js('return document.activeElement.id === "find"')
            js('let f=document.querySelector("#find");f.value=arguments[0];f.dispatchEvent(new Event("input",{bubbles:true}))', query)

        command("/url", {"url": url})
        visible = 'document.querySelector("#input")?.offsetHeight > 0 && document.querySelector("#input").getBoundingClientRect().bottom <= innerHeight'
        wait(visible)
        wait('document.querySelector(".tool-key[data-v=api]") != null')
        wait('!!document.querySelector("button[data-a=send]:enabled")')
        js('document.querySelector("#input").value = "Hello"')
        click('button[data-a=send]')
        wait('!!document.querySelector("button[data-a=stop]")')
        js('window.draft = document.querySelector("#input"); draft.value = "Second turn"')
        click('.tool-key[data-v=monitor]')
        wait('document.querySelector(".mon")?.innerText.includes("Decode speed")')
        assert js('return document.querySelector("#body").scrollTop == 0')
        assert js("return " + visible)
        assert js('return document.querySelector("#workspace").inert && !!document.querySelector("#hist")')
        assert js('return !document.querySelector("#sidebar [data-a=view], [data-v=chat][data-a=view]")')
        provider.resume.set()
        wait('document.querySelector(".mon")?.innerText.includes("Last call")')
        click('.conv.active .session-link')
        wait('!document.querySelector("#workspace").inert')
        wait('document.querySelector("#hist")?.innerText.includes("Hello world")')
        assert js('return draft === document.querySelector("#input") && draft.value === "Second turn"')
        js('draft.value += "\\nMore context".repeat(45)')
        click('button[data-a=send]')
        wait('document.querySelector("#hist")?.innerText.split("Hello world").length === 3')
        wait(visible)

        # A sidebar query leaves the conversation mounted and opens a matching message.
        js('window.thread = document.querySelector("#hist")')
        search("Second turn")
        wait('document.querySelector(".hit mark")?.textContent === "Second"')
        assert js('return thread === document.querySelector("#hist")')
        key("ArrowDown")
        assert js('return document.activeElement.classList.contains("hit")')
        key("ArrowUp")
        key("Enter")
        wait('document.querySelector(".msg.found")?.innerText.includes("Second turn")')
        assert js('return !document.querySelector("#find").value')

        # Escape closes the innermost form before its panel.
        js('window.reader = document.querySelector("#body"); reader.scrollTop = 90')
        assert js('return reader.scrollTop === 90')
        click('.tool-key[data-v=asters]')
        wait('!!document.querySelector("#panel-head [data-a=aster-new]")')
        click('#panel-head [data-a=aster-new]')
        wait('document.querySelector("#app").inert')
        key("Escape")
        wait('!document.querySelector("#app").inert')
        assert js('return !!document.querySelector("#layer.open")')
        key("Escape")
        wait('!document.querySelector("#workspace").inert')
        assert js('return reader.scrollTop === 90 && document.activeElement.dataset.v === "asters"')
        click('.tool-key[data-v=api]')
        wait('!!document.querySelector("#api-status")')
        p = free_port()
        js("document.querySelector('[name=port]').value = arguments[0]", str(p))
        help_for("api", "Remote access")
        help_for("logging", "100 completed requests", escape=False)
        assert js('return document.querySelector("[name=port]").value') == str(p)
        time.sleep(1.2)   # a poll while editing the port
        click('[data-a=api][data-v=save]')
        wait(f'document.querySelector("#api-status").innerText.includes(":{p}/v1")')
        assert api(f"http://127.0.0.1:{p}", "/v1/models")["data"][0]["id"] == SMALL
        wait('document.querySelector(".api-log tbody").innerText.includes("GET /v1/models")')
        click('[data-a=api][data-v=clear]')
        wait('document.querySelector(".api-log tbody").innerText.includes("No requests yet")')
        click('#panel-close')
        wait(visible)
        wait('document.querySelector("#hist")?.innerText.includes("Hello world")')
        assert provider.calls == 2
        assert js('return document.querySelectorAll("#card .signal").length === 2')
        assert not js('return document.querySelector("#card").innerText.includes(arguments[0])', SMALL)

        click('.tool-key[data-v=api]')
        wait('!!document.querySelector("#key-name")')
        js('document.querySelector("#key-name").value = "Laptop"')
        help_for("keys", "remote key")
        assert js('return document.querySelector("#key-name").value') == "Laptop"
        click('[data-v=generate]')
        wait('document.querySelector(".new-key")?.textContent.length === 71')
        time.sleep(1.2)
        assert js('return !!document.querySelector(".new-key")')
        click('#modal [data-a=close]')
        wait('!document.querySelector(".new-key") && document.querySelector(".manage-row")?.innerText.includes("Laptop")')
        js('window.confirm = () => true')
        click('.manage-row .danger')
        wait('document.querySelector("#api-status").innerText.includes("No active keys")')
        click('#panel-close')
        wait('!!document.querySelector(".conv.active .del svg")')
        # An attachment is already on disk even before its message is sent.
        sid = api(url, "/api/sessions")[0]["id"]
        folder = Path(api(url, f"/api/sessions/{sid}")["files_dir"])
        js('''const dataTransfer = new DataTransfer();
              dataTransfer.items.add(new File(["temporary"], "unsent.txt"));
              document.dispatchEvent(new DragEvent("drop", {dataTransfer}));''')
        wait('document.querySelector(".chip:not(.up):not(.fail)")?.innerText.includes("unsent.txt")')
        assert (folder / "unsent.txt").read_text() == "temporary"
        # A click on the nested SVG must not open the session.
        js('document.querySelector(".conv.active .del svg use").dispatchEvent(new MouseEvent("click", {bubbles:true}))')
        wait('!document.querySelector(".conv .del") && !!document.querySelector(".conv.draft")')
        assert not folder.parent.exists()
        assert not js('return document.body.innerText.includes("unsent.txt")')
        click('.addproj')
        wait('!!document.querySelector("#modal [name=name]")')
        js('document.querySelector("#modal [name=name]").value = "Demo"')
        click('[data-a=project-save]')
        wait('document.querySelectorAll(".proj").length === 2')
        click('.tool-key[data-v=settings]')
        click('#groups [data-group=access]')
        wait('document.querySelector(".remote .listen")?.innerText.includes("127.0.0.1:")')
        assert js('return document.querySelector(".remote").innerText.includes("This computer only")')
        js('document.querySelector(".remote input").value = "test-remote-key"')
        help_for("remote", "OpenAI-compatible API")
        help_for("telegram", "pairing code", escape=False)
        assert js('return document.querySelector(".remote input").value') == "test-remote-key"
        click('[data-a=remote-save]')
        wait('document.querySelector(".remote .badge")?.innerText.includes("Key saved · local only")')
        assert not js('return document.querySelector(".remote input").value')
        click('[data-a=remote-off]')
        wait('document.querySelector(".remote .badge")?.innerText === "Off"')
        assert not api(url, "/api/state")["settings"]["remote"]
        click('#groups [data-group=workspace]')
        wait('!!document.querySelector(".settings [data-a=project-del]")')
        click('#panel-close')
        # The gear and the destructive action must be discoverable without hovering.
        gear = '.prow [data-a=project-edit]:not([data-v=chat])'
        assert js('return getComputedStyle(document.querySelector(arguments[0])).opacity === "1"', gear)
        pid = js('return document.querySelector(arguments[0]).dataset.v', gear)
        roots = []
        for title in ("Design", "Notes"):
            session = api(url, "/api/sessions", {"project": pid, "title": title})
            folder = Path(session["files_dir"])
            (folder / "report.txt").write_text("temporary")
            roots.append(folder.parent)
        wait('document.querySelectorAll(".proj .del").length === 2')
        click(gear)
        wait('document.querySelector("#removal-scope")?.innerText.includes("2 sessions")')
        delete = '#modal [data-a=project-del]'
        assert js('return document.querySelector(arguments[0]).getBoundingClientRect().bottom <= innerHeight', delete)
        js('window.confirm = text => { window.promptText = text; return false }')
        click(delete)
        assert js('return promptText.includes("Demo") && promptText.includes("attachments")')
        assert all(root.is_dir() for root in roots)
        js('window.confirm = () => true')
        click(delete)
        wait('document.querySelectorAll(".proj").length === 1')
        assert not any(root.exists() for root in roots)
        assert api(url, "/api/sessions") == []
        assert [p["id"] for p in api(url, "/api/state")["projects"]] == ["chat"]

        # Narrow viewports keep access to all sessions and tools.
        command("/goog/cdp/execute", {"cmd": "Emulation.setDeviceMetricsOverride",
                "params": {"width": 375, "height": 780, "mobile": True, "deviceScaleFactor": 1}})
        wait('document.querySelector("#sidebar").inert')
        click('#side-open')
        wait('document.querySelector("main").inert && document.querySelector("#find").offsetWidth > 0')
        chat = api(url, "/api/sessions", {"project": "chat"})
        wait('!!document.querySelector(".conv .del")')
        click('.prow [data-a=project-edit][data-v=chat]')
        wait('!!document.querySelector("#modal [data-a=project-clear]")')
        click('#modal [data-a=project-clear]')
        wait('!document.querySelector(".conv .del") && !document.querySelector("#modal .dialog")')
        assert not Path(chat["files_dir"]).parent.exists()
        assert js('return !!document.querySelector(".prow [data-v=chat]")')
        key("Escape")
        wait('!document.querySelector("main").inert')
        for tool in ["settings", "api", "explore", "monitor", "asters"]:
            click(f'.tool-key[data-v={tool}]')
            wait(f'document.querySelector("#layer.open")?.dataset.tool === "{tool}" && !!document.querySelector("#panel-content").firstChild')
            if tool == "settings":
                click('#groups [data-group=access]')
                help_for("remote", "private network", escape=False)
            elif tool == "api":
                help_for("api", "separate port")
            assert js('return document.documentElement.scrollWidth <= innerWidth && document.documentElement.scrollHeight <= innerHeight')
            key("Escape")
            wait('!document.querySelector("#layer.open")')
        command("/goog/cdp/execute", {"cmd":"Emulation.clearDeviceMetricsOverride", "params":{}})

        # Hold a managed backend in warm-up while navigating and typing.
        with tempfile.TemporaryDirectory() as tmp:
            exe = mock_backends(Path(tmp))
            if not json.loads(subprocess.check_output([exe, "models"])).get("ollama"):
                print("Skipping managed startup test on low-capacity host")
                return
            gate = Path(tmp) / "calls.load"
            gate.touch()
            with serve(exe, "--engine", "ollama", "-m", SMALL) as loading:
                project = api(loading, "/api/projects", {"name": "Startup"})
                api(loading, "/api/sessions", {"project": project["id"], "title": "Earlier session"})
                command("/url", {"url": loading})
                wait('document.querySelector("#side")?.innerText.includes("Earlier session")')
                wait('document.querySelector("#card")?.innerText.includes("Loading")')
                assert js('return document.querySelectorAll("#tools .tool-key").length === 5')
                assert js('return document.querySelector("[data-a=send]").disabled')
                js('window.draft = document.querySelector("#input"); draft.value = "Still here"')
                js('draft.dispatchEvent(new KeyboardEvent("keydown", {key:"Enter", bubbles:true}))')
                assert js('return draft.value === "Still here"')
                search("Earlier")
                wait('document.querySelector(".hit")?.innerText.includes("Earlier session")')
                assert js('return !!document.querySelector("#input") && !document.querySelector("#layer.open")')
                assert api(loading, "/api/readiness")["activating"]
                gate.unlink()
                wait('document.querySelectorAll("#card .green").length === 2')
                assert js('return document.querySelector("#find").value === "Earlier"')
                click('#clear-search')
                wait('document.querySelector("[data-a=send]")?.disabled === false')
                assert js('return draft === document.querySelector("#input") && draft.value === "Still here"')


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as td, ThreadingHTTPServer(("127.0.0.1", 0), Chat) as provider:
        provider.resume = threading.Event()
        provider.calls = 0
        threading.Thread(target=provider.serve_forever, daemon=True).start()
        try:
            with serve(ROOT / "asterism", "--data", td, "--engine", "vllm", "-m", SMALL,
                       "--model-url", f"http://127.0.0.1:{provider.server_port}/v1") as url:
                check(url, provider)
        finally:
            provider.resume.set()
            provider.shutdown()
    print("Web UI passed chat, sidebar search, panel navigation, mobile layout, startup, API keys and deletion")
