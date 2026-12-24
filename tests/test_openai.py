"""Public routes, online port changes and metadata-only logs. Loopback only."""
import concurrent.futures
import json
from pathlib import Path
from urllib.error import HTTPError
import socket
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.request import Request, urlopen

from test_models import ROOT, SMALL, api, serve


class Provider(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def send(self, data, mime="application/json"):
        self.send_response(200)
        self.send_header("Content-Type", mime)
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        if self.path == "/metrics":
            metrics = (f'vllm:{key}{{model_name="{SMALL}"}} {value}\n' for key, value in {
                "num_requests_running": 0, "generation_tokens_total": 12,
                "request_prefill_time_seconds_sum": 1.5, "request_prefill_time_seconds_count": 3,
                "request_decode_time_seconds_sum": 6, "request_decode_time_seconds_count": 3,
                "prompt_tokens_cached_total": 123, "request_success_total": 3,
            }.items())
            self.send(("".join(metrics) + 'vllm:request_success_total{model_name="other"} 97\n').encode(), "text/plain")
        else:
            self.send(json.dumps({"data": [{"id": SMALL}]}).encode())

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        usage = {"prompt_tokens": 15, "completion_tokens": 3}
        if not body.get("stream"):
            self.send(json.dumps({"usage": usage}).encode())
            return
        self.send(b'data: {"choices":[{"delta":{"content":"private-answer"}}],"usage":{"prompt_tokens":15,'
                  b'"completion_tokens":1}}\r\n\r\n', "text/event-stream")
        self.server.started.set()
        self.server.release.wait(10)
        self.wfile.write(b'data: {"choices":[],"usage":{"prompt_tokens":15,"completion_tokens":3}}\n\ndata: [DONE]\n\n')


def free_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def completion(base, key, status=200, *, header="Authorization"):
    headers = {header: "Bearer " + key if header == "Authorization" else key}
    req = Request(base + "/v1/completions", data=b'{}', headers=headers)
    try:
        with urlopen(req, timeout=4) as response:
            assert response.status == status
    except HTTPError as exc:
        assert exc.code == status


def check(provider, data):
    args = [ROOT / "asterism", "--data", data, "--engine", "vllm", "-m", SMALL,
            "--model-url", f"http://127.0.0.1:{provider.server_port}/v1"]
    ctrl = "/api/openai"
    with serve(*args) as web:
        pid = api(web, "/health")
        state = api(web, ctrl)
        assert state["port"] == 0 and state["enabled"] and not state["log"]
        assert api(web, "/v1/models")["data"][0]["id"] == SMALL
        port = free_port()
        base = f"http://127.0.0.1:{port}"
        config = dict(port=port, enabled=True, logging=True)
        for value in [-1, 65536, 1.5, "8080", None]:
            api(web, ctrl, dict(config, port=value), 400)
        api(web, ctrl, dict(config, port=state["web_port"]), 409)
        assert api(web, ctrl, config)["port"] == port
        api(web, "/v1/models", status=404)
        for path in ("/", "/api/state", ctrl, "/v1/diag", "/metrics", "/health"):
            api(base, path, status=404)
        api(web, ctrl, dict(config, port=provider.server_port), 409)
        assert api(base, "/v1/models?private-query")["data"][0]["id"] == SMALL
        assert api(web, "/health") == pid
        api(base, "/v1/chat/completions", ["private-prompt"], 400)
        api(base, "/v1/completions", {"prompt": "private-prompt"})
        state = api(web, ctrl)
        assert state["log"][0]["input"] == 15 and state["log"][0]["output"] == 3
        assert state["log"][1]["status"] == 400 and state["errors"] == 1
        assert "private-" not in json.dumps(state)
        api(web, ctrl, {"clear": True})
        with concurrent.futures.ThreadPoolExecutor(1) as pool:
            future = pool.submit(api, base, "/v1/chat/completions", {"stream": True}, timeout=15)
            try:
                assert provider.started.wait(4)
                for _ in range(50):
                    d = api(web, "/v1/diag")
                    if d.get("call_output") == 1:
                        break
                    time.sleep(.02)
                assert d["active_calls"] == d["call_api"] == d["call_output"] == d["call_chunks"] == 1, d
                assert d["call_prompt"] == 15 and d["call_ttft"] >= 0 and d["running"] == 0
                assert d["completed_requests"] == 3 and d["cached_tokens_total"] == 123
                assert d["prefill_seconds"] == .5 and d["decode_seconds"] == 2
                assert api(web, ctrl)["active"] == 1
                # Move the listener while the existing connection finishes.
                assert api(web, ctrl, dict(config, port=0))["port"] == 0
            finally:
                provider.release.set()
            result = future.result()
            assert "private-answer" in result and result.endswith("[DONE]\n\n")
        state = api(web, ctrl)
        assert not state["active"] and "private-" not in json.dumps(state)
        assert state["log"][0]["output"] == 3 and state["log"][0]["stream"]
        assert state["log"][0]["port"] == port
        for _ in range(102):
            api(web, "/v1/models")
        assert len(api(web, ctrl)["log"]) == 100
        assert not api(web, ctrl, dict(config, port=0, logging=False))["log"]
        api(web, "/v1/models")
        assert not api(web, ctrl)["log"]
        api(web, ctrl, dict(config, enabled=False))
        api(web, "/v1/models", status=404)
        api(web, ctrl, config)
    with serve(*args, "--api-key", "private-key") as web:
        state = api(web, ctrl)
        assert state["port"] == port and state["keyed"] and not state["log"]
        api(base, "/v1/completions", {"prompt": "private-prompt"}, 401)
        req = Request(base + "/v1/completions", data=b'{}', headers={"Authorization": "Bearer private-key"})
        with urlopen(req, timeout=4) as response:
            assert response.status == 200
        assert "private-" not in json.dumps(api(web, ctrl))
        api(web, ctrl, {"create_key": 42}, 400)
        first = api(web, ctrl, {"create_key": "Desktop"})["secret"]
        second = api(web, ctrl, {"create_key": "Laptop"})["secret"]
        assert first != second and first.startswith("sk-ast-")
        state = api(web, ctrl)
        assert state["cli_keyed"] and state["keyed"]
        one, two = state["keys"]
        assert one == {"name": "Desktop", "id": first[-12:]}
        assert two == {"name": "Laptop", "id": second[-12:]}
        for key in ["private-key", first, second]:
            completion(base, key)
            assert key not in json.dumps(state) and key not in (Path(data) / "openai.json").read_text()
        completion(base, second, header="x-api-key")
        completion(base, "incorrect", 401)
        api(web, ctrl, {"revoke_key": "unknown"}, 400)
        api(web, ctrl, {"revoke_key": one["id"]})
        completion(base, first, 401)
        completion(base, second)
        api(web, ctrl, dict(config, logging=False))
    with serve(*args) as web:
        state = api(web, ctrl)
        assert state["keys"] == [two] and not state["cli_keyed"]
        completion(base, "private-key", 401)
        completion(base, first, 401)
        completion(base, second)
        api(web, ctrl, dict(config, port=0))
        completion(web, second)
        api(web, ctrl, {"revoke_key": two["id"]})
        completion(web, second, 401)
        api(web, "/v1/completions", {}, 401)
        api(web, ctrl, config)
    with socket.socket() as occupied:
        occupied.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        occupied.bind(("127.0.0.1", port))
        occupied.listen()
        with serve(*args) as web:
            assert api(web, ctrl)["failed"] and api(web, ctrl)["keyed"]
            api(web, "/v1/models", status=404)
            assert not api(web, ctrl, dict(config, port=0))["failed"]
            assert api(web, "/v1/models")["data"][0]["id"] == SMALL
            api(web, "/v1/completions", {}, 401)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as data, ThreadingHTTPServer(("127.0.0.1", 0), Provider) as provider:
        provider.started = threading.Event()
        provider.release = threading.Event()
        threading.Thread(target=provider.serve_forever, daemon=True).start()
        try:
            check(provider, data)
        finally:
            provider.shutdown()
    print("OpenAI API, live telemetry, listener recovery and request logs passed")
