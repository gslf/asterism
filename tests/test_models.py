"""Catalog, resumable downloads, backend launch and OpenAI transport. No network beyond loopback."""
import contextlib
import json
import os
from pathlib import Path
import shutil
import socket
import struct
import subprocess
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.error import HTTPError
from urllib.request import Request, urlopen

ROOT = Path(__file__).resolve().parents[1]
CATALOG = json.loads((ROOT / "models.json").read_text())
INTERNAL = "asterism-inferenz"
SMALL = "qwen2.5-1.5b-instruct"


class Model(BaseHTTPRequestHandler):
    def do_POST(self):
        assert self.path == "/v1/chat/completions"
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.requests.append(body)
        self.send_response(200)
        self.end_headers()
        if body.get("stream"):
            self.wfile.write(b'data: {"choices":[{"delta":{"content":"hello"},"finish_reason":"stop"}]}\n\n'
                             b'data: [DONE]\n\n')
        else:
            self.wfile.write(json.dumps({"model": body["model"]}).encode())


def api(base, path, body=None, status=200, *, timeout=5):
    req = Request(base + path, json.dumps(body).encode() if body is not None else None,
                  {"Content-Type": "application/json"})
    try:
        with urlopen(req, timeout=timeout) as res:
            assert res.status == status
            data = res.read().decode()
            return data if data.startswith("data:") else json.loads(data)
    except HTTPError as exc:
        if exc.code != status:
            raise
        return json.load(exc)


@contextlib.contextmanager
def serve(exe, *args):
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    url = f"http://127.0.0.1:{port}"
    with subprocess.Popen([exe, "serve", "--port", str(port), *args]) as process:
        try:
            for _ in range(100):
                assert process.poll() is None
                try:
                    api(url, "/health")
                    break
                except OSError:
                    time.sleep(.05)
            else:
                raise RuntimeError("server failed to start")
            yield url
        finally:
            process.terminate()
            process.wait(5)


def mock_backends(tmp):
    exe = tmp / "asterism"
    shutil.copy(ROOT / "asterism", exe)
    os.environ.update(ASTERISM_INSTALL_ROOT=str(tmp), PATH=f"{tmp}:{os.environ['PATH']}", XDG_DATA_HOME=str(tmp / "data"),
                      TEST_CATALOG=str(ROOT / "models.json"), TEST_LOG=str(tmp / "calls"))
    # Simulate capacity independently of a CI runner's GPU. Never load a real CUDA context.
    driver = tmp / "driver.c"
    driver.write_text("""
#include <stdlib.h>
int cuInit(unsigned f) {return !getenv("TEST_GPU");}
int cuDeviceGet(int *d,int i) {*d=0;return 0;}
int cuDeviceComputeCapability(int *a,int *b,int d) {*a=8;*b=0;return 0;}
int cuDevicePrimaryCtxRetain(void **p,int d) {*p=0;return 0;}
int cuDevicePrimaryCtxRelease_v2(int d) {return 0;}
int cuCtxPushCurrent_v2(void *p) {return 0;}
int cuCtxPopCurrent_v2(void **p) {return 0;}
int cuMemGetInfo_v2(size_t *n,size_t *t) {*n=*t=(size_t)atoi(getenv("TEST_GPU")) << 30;return 0;}
""")
    subprocess.run(["cc", "-shared", "-fPIC", driver, "-o", tmp / "libcuda.so.1"], check=True)
    os.environ["LD_LIBRARY_PATH"] = str(tmp)
    os.environ.pop("TEST_GPU", None)

    # Stand-ins never contact HF or launch inference. Sparse files model multi-GB weights.
    for command in ["curl", "uv", "ollama"]:
        tool = tmp / command
        tool.write_text(r'''#!/usr/bin/env python3
import sys, os, json
from pathlib import Path
with open(os.environ["TEST_LOG"], "a") as log:
    print(json.dumps(sys.argv), file=log)
if Path(sys.argv[0]).name == "curl":
    files = json.load(open(os.environ["TEST_CATALOG"]))
    model = next(m for group in files.values() for m in group.values()
                 if sys.argv[-1].startswith(f"https://huggingface.co/{m['repo']}/resolve/{m['revision']}/"))
    assert sys.argv[sys.argv.index("-C") + 1] == "-"
    dst = Path(sys.argv[sys.argv.index("-o") + 1])
    assert dst.name.endswith(".part")
    name = sys.argv[-1].rsplit("/", 1)[1]
    if os.getenv("INTERRUPT_NATIVE") and name.endswith(".gguf"):
        import time
        assert dst.stat().st_size == model["files"][name] - 4096
        time.sleep(.6)
        sys.exit(56)
    with dst.open("ab") as f:
        if dst.name.endswith("gguf.part") and "1.5b" in dst.name:
            import time
            f.truncate(model["files"][name] // 2)
            time.sleep(.6)
        f.truncate(4 if os.getenv("SHORT") else model["files"][name])
elif Path(sys.argv[0]).name == "uv":
    if sys.argv[1] == "pip":
        import shutil
        if "--torch-backend=cpu" in sys.argv:
            assert "%2Bcpu" in sys.argv[-1] and "#sha256=" in sys.argv[-1]
        else:
            assert "--torch-backend=auto" in sys.argv and "vllm==0.35.0" in sys.argv
            import time
            print("torch --------------- 512.00 MiB/1.00 GiB    vllm --------------- 2.00 MiB/8.00 MiB",
                  file=sys.stderr, flush=True)
            time.sleep(.6)
        dest = Path(sys.argv[sys.argv.index("--python")+1]).with_name("vllm")
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(sys.argv[0], dest)
elif sys.argv[1] == "serve":
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    vllm = Path(sys.argv[0]).name == "vllm"
    if vllm:
        assert sys.argv[sys.argv.index("--max-logprobs")+1] == "-1"
        if "-cpu/" in sys.argv[0]:
            assert os.getenv("VLLM_CPU_KVCACHE_SPACE") == "4"
            if os.uname().machine == "x86_64":
                assert sys.argv[sys.argv.index("--worker-cls")+1] == "asterism_cpu.AsterismCPUWorker"
                worker = Path(os.environ["PYTHONPATH"].split(":")[0]) / "asterism_cpu.py"
                compile(worker.read_text(), str(worker), "exec")
            assert "bfloat16" in sys.argv and "--kv-cache-memory-bytes" not in sys.argv
        else:
            assert "half" in sys.argv and "--kv-cache-memory-bytes" in sys.argv
            assert "--worker-cls" not in sys.argv
    port = int(sys.argv[sys.argv.index("--port")+1] if vllm else os.environ["OLLAMA_HOST"].split(":")[1])
    model = sys.argv[sys.argv.index("--served-model-name")+1] if vllm else ""
    class Handler(BaseHTTPRequestHandler):
        def answer(self, data, status=200):
            self.send_response(status)
            self.end_headers()
            self.wfile.write(json.dumps(data).encode())
        def do_GET(self):
            if self.path == "/api/ps":
                loaded = getattr(self.server, "loaded", "")
                if Path(os.environ["TEST_LOG"] + ".evicted").exists():
                    loaded = ""
                self.answer({"models": [{"name": loaded + ":latest", "size": 2000000000, "size_vram": 1000000000,
                                          "context_length": 8192}] if loaded else []})
                return
            if self.path == "/metrics":
                self.send_response(200)
                self.end_headers()
                self.wfile.write(("# HELP vllm:num_requests_running test\n"
                    'vllm:num_requests_running{model_name="other"} 12\n'
                    'vllm:num_requests_running{model_name="'+model+'"} 2\n'
                    "vllm:num_requests_waiting 3\nvllm:kv_cache_usage_perc 0.125\n"
                    "vllm:generation_tokens_total 166\nvllm:prefix_cache_queries_total 0\n"
                    "vllm:time_to_first_token_seconds_count 2\nvllm:time_to_first_token_seconds_sum 5\n"
                    "vllm:inter_token_latency_seconds_count 165\nvllm:inter_token_latency_seconds_sum 16.5\n").encode())
                return
            self.answer({"data":[{"id":model}]} if vllm else {"version":"1"})
        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            if self.path == "/tokenize":
                self.answer({"tokens":[1,2],"max_model_len":32768})
            elif self.path == "/detokenize":
                token = body["tokens"][0]
                self.answer({"prompt":{3:" red",4:" blue"}.get(token,str(token))})
            elif self.path == "/v1/completions":
                assert body["prompt"] == [1,2,4] and body["return_tokens_as_token_ids"]
                assert body["logprobs"] == -1 and body["temperature"] == 0
                assert not getattr(self.server, "computed", False), "recomputed a cached prefix"
                self.server.computed = True
                scores = {"token_id:"+str(i+3):-2.35217-i/10 for i in reversed(range(150))}
                self.answer({"choices":[{"logprobs":{"tokens":["token_id:3"], "top_logprobs":[scores]}}]})
            elif self.path == "/api/generate" and body.get("raw"):
                assert body["top_logprobs"] == 20 and body["prompt"] == "A blue"
                scores = [{"token":" sky","logprob":-0.5}] + [{"token":str(i),"logprob":-4-i/10} for i in range(19)]
                self.answer({"prompt_eval_count":17,"logprobs":[{"token":" sky","logprob":-0.5,"top_logprobs":scores}]})
            elif self.path == "/api/generate":
                assert body["keep_alive"] == -1
                gate = Path(os.environ["TEST_LOG"] + ".load")
                if gate.exists():
                    import time
                    for _ in range(500):
                        if not gate.exists():
                            break
                        time.sleep(.02)
                self.server.loaded = body["model"]
                fail = Path(os.environ["TEST_LOG"] + ".fail").exists() and "3b" in body["model"]
                self.answer({"done":not fail}, 500 if fail else 200)
            else:
                if body.get("hold"):
                    import time
                    flag = Path(os.environ["TEST_LOG"] + ".busy")
                    flag.touch()
                    time.sleep(.5)
                    flag.unlink()
                self.answer({"model":body["model"]})
    ThreadingHTTPServer(("127.0.0.1",port),Handler).serve_forever()
elif sys.argv[1] == "create":
    assert Path(sys.argv[-1]).exists()
''')
        tool.chmod(0o755)

    return exe


def check(tmp):
    exe = mock_backends(tmp)

    def wait(url):
        for _ in range(160):
            state = api(url, "/api/state")
            if not state["downloading"]:
                return state
            time.sleep(.05)
        raise AssertionError(state["download_status"])

    def transfers(url, kind):
        for _ in range(160):
            rows = api(url, "/api/downloads")
            # The lock is visible before the fake curl creates its .part file.
            # Sample the first write, then verify its exact byte count below.
            if rows and rows[0]["kind"] == kind and (kind != "model" or rows[0]["received"] > 0):
                return rows
            time.sleep(.04)
        raise AssertionError((kind, rows))

    def cli(*args, fail=False):
        result = subprocess.run([exe, *args], input="", text=True, capture_output=True, timeout=15)
        assert bool(result.returncode) == fail, (args, result.stderr)
        return result.stderr if fail else result.stdout

    listing = json.loads(cli("models"))
    assert all(m["device"] == "CPU" and not m["vram"] for m in listing.get("vllm", []))
    for engine, entries in listing.items():
        assert all(m["id"] in CATALOG[engine] and m["disk"] >= m["bytes"] and m["ram"] > 0 for m in entries)
    assert "unknown engine" in cli("models", "--engine", "wrong", fail=True)
    assert "unsupported model" in cli("download", "--engine", INTERNAL, "-m", SMALL, fail=True)
    assert "unsupported model" in cli("serve", "--engine", "vllm", "-m", "qwen3.8-flash-next", fail=True)
    # Even a GGUF with the right architecture and a renamed extension lacks the custom recipe.
    fake = tmp / "fake.asterism.gguf"
    def string(b):
        return struct.pack("<Q", len(b)) + b
    fake.write_bytes((struct.pack("<4sIQQ", b"GGUF", 3, 0, 1) + string(b"general.architecture") +
                      struct.pack("<I", 8) + string(b"qwen3.8-flash-next")).ljust(4096, b"\0"))
    assert "custom" in cli("run", "-m", fake, fail=True)
    assert not (tmp / "calls").exists()

    pair = {"inference_engine": "ollama", "model_id": SMALL}
    with serve(exe) as url:
        assert api(url, "/api/state")["inference_engine"] == "setup"
        # Native models share models/. Exercise the server's fetch helper
        # without requiring enough physical memory to activate a 95B model.
        folder = tmp / "models"
        folder.mkdir(exist_ok=True)
        for mid, worker in [("qwen4-35b-a3b", "asterism-qwen4"), ("nemochonk-nano-95b-a7b-preview", "asterism-nano")]:
            m = CATALOG[INTERNAL][mid]
            assert m["repo"] == f"gioeleslfierro/{mid}-asterism" and len(m["sha256"]) == 64
            weight, license_name = m["files"]
            size = m["files"][weight]
            part = folder / (weight + ".part")
            with part.open("wb") as stream:
                stream.truncate(size - 4096)
            assert mid not in {row["id"] for row in json.loads(cli("models")).get(INTERNAL, [])}
            (tmp / worker).symlink_to(exe)
            fetch = ["__backend", "fetch", INTERNAL, mid, "0", "cpu"]
            with subprocess.Popen([exe, *fetch], env=dict(os.environ, INTERRUPT_NATIVE="1")) as pending:
                row, = transfers(url, "model")
                assert row["model"] == mid and row["received"] == size - 4096 and row["total"] == size
                assert "busy" in cli(*fetch, fail=True)
                assert pending.wait(5) != 0
            assert not (folder / weight).exists() and api(url, "/api/downloads") == []
            # An installed conversion only needs its missing license. Repeated fetches are offline.
            with (folder / weight).open("wb") as stream:
                stream.truncate(size)
            cli(*fetch)
            assert ((folder / weight).with_suffix("." + license_name)).stat().st_size == m["files"][license_name]
            calls = (tmp / "calls").read_text()
            assert f"/{m['repo']}/resolve/{m['revision']}/{weight}" in calls
            cli(*fetch)
            assert (tmp / "calls").read_text() == calls
        for path in ["/api/settings", "/api/download"]:
            api(url, path, dict(pair, inference_engine=INTERNAL), 400)
            api(url, path, dict(pair, model_id="../escape"), 400)
        for key, value in [("min_p", 2), ("temperature", -1), ("top_p", 0), ("top_k", 1.5), ("top_k", "3")]:
            api(url, "/api/settings", {key:value}, 400)
        parameters = dict(temperature=.8, min_p=.2, top_p=.9, top_k=14)
        saved = api(url, "/api/settings", parameters)["settings"]
        assert all(saved[k] == v for k,v in parameters.items())
        api(url, "/api/benchmark", {})
        api(url, "/api/benchmark", {}, 409)
        state = wait(url)
        assert state["benchmark"]["cpu"] > 0 and state["benchmark"]["ram"] > 0
        assert state["benchmark"]["gpu"] == 0
        if not listing.get("ollama"):
            print("Insufficient RAM or disk space for managed integration fixture")
            return
        assert state["catalog"]["ollama"][0]["tok_s"] > 0
        api(url, "/api/download", pair)
        row, = transfers(url, "model")
        assert row["model"] == SMALL and row["received"] * 2 == row["total"] and row["percent"] == 50
        state = wait(url)
        assert state["downloads"] == [] and api(url, "/api/downloads") == []
        assert state["download_status"].startswith("Downloaded"), state["download_status"]
        assert state["inference_engine"] == "setup"
        assert api(url, "/api/readiness")["model_state"] == "unloaded"
        (tmp / "calls.load").touch()
        api(url, "/api/settings", pair)
        for _ in range(120):
            r = api(url, "/api/readiness")
            if r["engine_state"] == "ready":
                break
            time.sleep(.04)
        assert r["model"] == SMALL and r["model_state"] == "loading" and r["activating"], r
        project = api(url, "/api/projects", {"name": "While loading"})["id"]
        session = api(url, "/api/sessions", {"project": project})["session"]["id"]
        path = f"/api/sessions/{session}"
        api(url, path, {"title": "Draft"})
        assert api(url, path)["session"]["title"] == "Draft"
        api(url, path + "/send", {"text": "wait"}, 409)
        api(url, path + "/draft", {"text": "wait"}, 409)
        assert not api(url, path)["messages"]
        for target in [path, f"/api/projects/{project}"]:
            with urlopen(Request(url + target, method="DELETE"), timeout=2) as res:
                assert res.status == 200
        assert api(url, "/api/readiness")["activating"]
        (tmp / "calls.load").unlink()
        state = wait(url)
        assert api(url, "/api/readiness")["model_state"] == "ready"
        assert state["diagnostics"] and not state["engine"]
        diag = api(url, "/v1/diag")
        assert diag["model_loaded"] and diag["model_bytes"] == 2000000000 and diag["vram_bytes"] == 1000000000
        assert diag["context_length"] == 8192 and diag["model"] == SMALL
        (tmp / "calls.evicted").touch()
        assert api(url, "/v1/diag")["model_loaded"] == 0
        r = api(url, "/api/readiness")
        assert r["engine_state"] == "ready" and r["model_state"] == "unloaded"
        (tmp / "calls.evicted").unlink()
        assert api(url, "/api/readiness")["model_state"] == "ready"
        assert state["model_id"] == state["settings"]["model_id"] == SMALL, state["download_status"]
        assert api(url, "/v1/chat/completions", {"model":"wrong"})["model"] == SMALL
        assert "FROM ./qwen2.5-" in (tmp / "models" / "ollama" / SMALL / "Modelfile").read_text()
        lab = api(url, "/api/explore", dict(prompt="A", tokens=[" blue"], model=SMALL, engine="ollama"))
        assert lab["total"] == 1 and not lab["partial"]
        assert lab["candidates"][0]["logprob"] == -.5
        assert lab["context"] == 17 and "entropy_bits" not in lab and "context_limit" not in lab
        assert 0 < lab["top_gap"] < lab["top5_mass"] < 1
        api(url, "/api/explore", dict(prompt="A", tokens=[], model=SMALL, engine="ollama", reasoning=True), 409)
        assert lab["candidates"][0]["pick"] and .60 < lab["candidates"][0]["prob"] < .61
        partial = api(url, "/api/explore", dict(prompt="A", tokens=[" blue"], model=SMALL, engine="ollama", min_p=0))
        assert partial["partial"] and len(partial["candidates"]) == 20 and "adjusted" not in partial["candidates"][0]
        api(url, "/api/explore", dict(prompt="A", tokens=[], model="stale", engine="ollama"), 409)
        api(url, "/api/settings", {"min_p":.15})
        assert "PARAMETER min_p 0.15" in (tmp / "models" / "ollama" / SMALL / "Modelfile").read_text()
        pending = []
        request = threading.Thread(target=lambda: pending.append(api(url, "/v1/chat/completions", {"hold":True})))
        request.start()
        for _ in range(100):
            if (tmp / "calls.busy").exists():
                break
            time.sleep(.01)
        api(url, "/api/settings", pair, 409)
        request.join(3)
        assert pending == [{"model": SMALL}]
        if len(listing["ollama"]) > 1:
            other = dict(pair, model_id="qwen2.5-3b-instruct")
            fail = tmp / "calls.fail"
            fail.touch()
            api(url, "/api/settings", other)
            state = wait(url)
            assert "failed" in state["download_status"] and state["settings"]["model_id"] == SMALL
            assert state["readiness"]["model"] == SMALL and state["readiness"]["model_state"] == "ready"
            assert api(url, "/v1/chat/completions", {"model":"wrong"})["model"] == SMALL
            fail.unlink()
            api(url, "/api/settings", other)
            state = wait(url)
            assert state["model_id"] == other["model_id"] and state["settings"]["model_id"] == other["model_id"]
            api(url, "/api/settings", pair)
            assert wait(url)["model_id"] == SMALL
    with serve(exe) as url:
        state = wait(url)
        assert state["model_id"] == SMALL and state["model_url"].startswith("http://127.0.0.1:")
    cli("run", "--engine", "ollama", "-m", SMALL)
    os.environ["TEST_GPU"] = "6"
    assert all(m["device"] == "CPU" for m in json.loads(cli("models", "--engine", "vllm")).get("vllm", []))
    os.environ["TEST_GPU"] = "10"
    if json.loads(cli("models", "--engine", "vllm")):
        os.environ["SHORT"] = "1"
        assert "wrong size" in cli("download", "--engine", "vllm", "-m", SMALL, fail=True)
        del os.environ["SHORT"]
        folder = tmp / "models" / "vllm" / SMALL
        assert (folder / "config.json.part").stat().st_size == 4
        with serve(exe) as url:
            state = wait(url)
            assert [m["id"] for m in state["catalog"]["vllm"] if m["device"] == "CUDA"] == [SMALL]
            assert state["downloads"] == []  # interrupted .part on disk
            api(url, "/api/settings", dict(pair, inference_engine="vllm"))
            packages = transfers(url, "runtime")
            assert api(url, "/api/readiness")["engine_state"] == "installing"
            assert {r["name"]: r["percent"] for r in packages} == {"torch": 50, "vllm": 25}
            state = wait(url)
            assert state["downloads"] == []
            assert state["inference_engine"] == "vllm" and state["device"] == "CUDA", state["download_status"]
            r = api(url, "/api/readiness")
            assert r["engine_state"] == r["model_state"] == "ready" and not r["activating"]
            diag = api(url, "/v1/diag")
            assert state["diagnostics"] and diag["running"] == 2 and diag["waiting"] == 3, diag
            assert diag["kv_fraction"] == .125 and "prefix_hit_fraction" not in diag
            assert diag["first_token_seconds"] == 2.5 and diag["decode_tps"] == 10
            assert b"asterism_generation_tokens_total 166" in urlopen(url + "/metrics").read()
            pos = dict(prompt="A", tokens=[4], model=SMALL, engine="vllm", seed=41)
            def inspect(**kw):
                return api(url, "/api/explore", dict(pos, **kw))
            lab = inspect()
            assert abs(lab["candidates"][0]["logprob"] + 2.35217) < 1e-5
            assert lab["candidates"][1]["text"] == " blue"
            assert lab["total"] == 16 and lab["draw_count"] <= 14
            assert lab["context"] == 3 and lab["context_limit"] == 32768
            assert "routing" not in lab and "cached_tokens" not in lab
            assert 0 < lab["top_gap"] < lab["top5_mass"] < 1
            assert 0 < lab["sample_entropy_bits"] < lab["entropy_bits"]
            greedy = inspect(temperature=0)
            assert greedy["sample_entropy_bits"] == 0 and greedy["entropy_bits"] == lab["entropy_bits"]
            api(url, "/api/explore", dict(pos, reasoning=True), 409)
            api(url, "/api/explore", dict(pos, reasoning="on"), 400)
            assert lab["candidates"][-1]["filtered"] == 0 < lab["candidates"][-1]["adjusted"]
            assert abs(sum(x["adjusted"] for x in lab["candidates"])-1) < 1e-5
            assert abs(sum(x["filtered"] for x in lab["candidates"])-1) < 1e-5
            assert inspect(temperature=0)["total"] == inspect(min_p=1)["total"] == 1
            assert inspect(temperature=2)["total"] == 38
            all_tokens = inspect(min_p=0)
            assert all_tokens["total"] == 150
            size = all_tokens["page_size"]
            pages = [inspect(min_p=0, offset=i) for i in range(0, 150, size)]
            assert [x["id"] for page in pages for x in page["candidates"]] == list(range(3,153))
            assert pages[-1]["draw"]["id"] == next(x["id"] for x in pages[0]["candidates"] if x["pick"])
            assert inspect(min_p=0, offset=149)["offset"] == pages[-1]["offset"]
            for key, value in [("min_p",1.01),("temperature",-1),("seed",0),("offset",.5)]:
                api(url, "/api/explore", dict(pos, **{key:value}), 400)
            assert api(url, "/api/state")["settings"]["min_p"] == .15
            assert api(url, "/v1/chat/completions", {"model":"wrong"})["model"] == SMALL
            assert not list(folder.glob("*.part"))
            api(url, "/api/settings", pair)
            assert wait(url)["inference_engine"] == "ollama"
    del os.environ["TEST_GPU"]
    if listing.get("vllm"):
        with serve(exe, "--setup") as url:
            api(url, "/api/settings", dict(pair, inference_engine="vllm"))
            state = wait(url)
            assert state["device"] == "CPU" and state["inference_engine"] == "vllm", state["download_status"]
            assert state["settings"]["min_p"] == .15
            assert api(url, "/v1/chat/completions", {"model":"wrong"})["model"] == SMALL

    with ThreadingHTTPServer(("127.0.0.1", 0), Model) as upstream:
        upstream.requests = []
        threading.Thread(target=upstream.serve_forever, daemon=True).start()
        for engine, model in [("ollama", "qwen2.5-3b-instruct"), ("vllm", "qwen2.5-7b-instruct")]:
            args = ["--engine", engine, "-m", model, "--model-url", f"http://127.0.0.1:{upstream.server_port}/v1"]
            assert "hello" in cli("run", *args, "-p", "hi")
            assert upstream.requests[-1]["model"] == model
            with serve(exe, *args) as url:
                assert api(url, "/v1/models")["data"][0]["id"] == model
                req = {"messages": [{"role": "user", "content": "hi"}], "model": "wrong"}
                assert api(url, "/v1/chat/completions", req)["model"] == model
                assert upstream.requests[-1]["temperature"] == .8
                if engine == "vllm": assert upstream.requests[-1]["min_p"] == .15
                assert "[DONE]" in api(url, "/v1/chat/completions", dict(req, stream=True, temperature=0))
                assert upstream.requests[-1]["temperature"] == 0
                sid = api(url, "/api/sessions", {"project": "chat"})["session"]["id"]
                api(url, f"/api/sessions/{sid}/send", {"text": "test"})
                for _ in range(100):
                    if "tools" in upstream.requests[-1]:
                        break
                    time.sleep(.05)
                for _ in range(50):
                    diag = api(url, "/v1/diag")
                    if diag["agent_completed"]: break
                    time.sleep(.05)
                assert diag["telemetry_available"] == 0 and diag["agent_completed"] == 1, diag
                assert "agent_last_tps" not in diag
                last = upstream.requests[-1]
                assert last.get("tools") and last["model"] == model and "reasoning_effort" not in last
        upstream.shutdown()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="asterism tests ") as d:
        check(Path(d))
    print("Model selection, downloads, backend commands, streamed agent and API passed")
