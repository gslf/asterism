"""Real browser regression for chat → Monitor → same chat and live API settings.

Run make test-web with Chromium and ChromeDriver on PATH. Only loopback is
used. No model, persistent browser profile or user sessions are needed.
"""
import json
import shutil
import subprocess
import tempfile
import threading
import time
from contextlib import contextmanager
from http.server import ThreadingHTTPServer
from urllib.request import Request, urlopen

from test_models import ROOT, SMALL, api, serve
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

        command("/url", {"url": url})
        visible = 'document.querySelector("#input")?.offsetHeight > 0 && document.querySelector("#input").getBoundingClientRect().bottom <= innerHeight'
        wait(visible)
        wait('document.querySelector(".nav[data-v=api]") != null')
        js('document.querySelector("#input").value = "Hello"')
        click('button[data-a=send]')
        wait('!!document.querySelector("button[data-a=stop]")')
        js('window.draft = document.querySelector("#input"); draft.value = "Second turn"')
        click('.nav[data-v=monitor]')
        wait('document.querySelector(".mon")?.innerText.includes("Decode speed")')
        assert js('return document.querySelector("#body").scrollTop == 0')
        assert not js("return " + visible)
        provider.resume.set()
        wait('document.querySelector(".mon")?.innerText.includes("Last call")')
        click('.nav[data-v=chat]')
        wait(visible)
        wait('document.querySelector("#hist")?.innerText.includes("Hello world")')
        assert js('return draft === document.querySelector("#input") && draft.value === "Second turn"')
        click('button[data-a=send]')
        wait('document.querySelector("#hist")?.innerText.split("Hello world").length === 3')
        wait(visible)
        click('.nav[data-v=api]')
        wait('!!document.querySelector("#api-status")')
        p = free_port()
        js("document.querySelector('[name=port]').value = arguments[0]", str(p))
        time.sleep(1.2)   # a poll while editing the port
        click('[data-a=api][data-v=save]')
        wait(f'document.querySelector("#api-status").innerText.includes(":{p}/v1")')
        assert api(f"http://127.0.0.1:{p}", "/v1/models")["data"][0]["id"] == SMALL
        wait('document.querySelector(".api-log tbody").innerText.includes("GET /v1/models")')
        click('[data-a=api][data-v=clear]')
        wait('document.querySelector(".api-log tbody").innerText.includes("No requests yet")')
        click('.nav[data-v=chat]')
        wait(visible)
        assert provider.calls == 2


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
    print("Web UI passed two chat turns, preserved draft, live Monitor and API configuration")
