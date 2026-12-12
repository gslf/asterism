#!/usr/bin/env python3
"""The agent bench: tasks the whole assistant does end to end, checked automatically, with time and tokens measured.

    python3 -I tests/agent_bench.py run [--url http://127.0.0.1:8080/v1] [--task ID,...] [--effort LEVEL]
                                        [--samples N] [--limit SECONDS] [--out DIR]
    python3 -I tests/agent_bench.py compare RUN RUN          two runs side by side
    python3 -I tests/agent_bench.py errors RUN...            failed tool calls and turn errors, grouped
    python3 -I tests/agent_bench.py recheck RUN              the checks again on a run's saved folders
    python3 -I tests/agent_bench.py replay RUN [--task ...]  the recorded model replies against this build's harness
    python3 -I tests/agent_bench.py selftest                 reference solutions pass, doing nothing fails

`run` starts its own `asterism serve --model-url URL` from this folder's build, with an empty data folder, inside
bubblewrap: the system is read-only, /home and /tmp are hidden, only the run's folder is writable. Sessions run in
full mode unless a task says otherwise. Each task starts in a fresh folder. A run keeps results.json, every session
(sessions/), every task's folder as it was left (work/) and errors.jsonl in its folder, by default
bench-runs/DATE-TIME.
"""
import argparse
import datetime
import http.client
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # -I leaves the script's folder out
import agent_bench_tasks as T   # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "asterism")
HIDDEN = ["/home", "/root", "/mnt", "/media", "/srv", "/run/user", "/run/media"]
PATH = "/usr/local/sbin:/usr/local/bin:/usr/bin:/bin"
KEEP = ("approval", "busy", "error", "question", "queued", "tool")   # events worth keeping (not the streamed text)


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def bwrap(writable, readable=(), net=False, cwd=None, home="/tmp"):
    """Read-only system, private /tmp, /home and the like hidden; only `writable` can be changed."""
    a = ["bwrap", "--ro-bind", "/", "/", "--dev", "/dev", "--proc", "/proc", "--tmpfs", "/tmp"]
    for d in HIDDEN:
        if os.path.isdir(d):
            a += ["--tmpfs", d]
    for p in readable:
        a += ["--ro-bind", p, p]
    for p in writable:
        a += ["--bind", p, p]
    a += ["--clearenv", "--setenv", "PATH", PATH, "--setenv", "HOME", home, "--setenv", "LANG", "C.UTF-8",
          "--unshare-pid", "--unshare-ipc", "--unshare-uts", "--die-with-parent", "--new-session"]
    if not net:
        a.append("--unshare-net")
    if cwd:
        a += ["--chdir", cwd]
    return a


def human(n):
    return f"{n / 1000:.1f}k" if n >= 1000 else str(n)


def mins(s):
    s = int(round(s))
    return f"{s // 3600}h{s % 3600 // 60:02d}m" if s >= 3600 else f"{s // 60}m{s % 60:02d}s" if s >= 60 else f"{s}s"


# ------------------------------------------------------------------------------------------------ the server

class Api:
    def __init__(self, port):
        self.port = port
        self.base = f"http://127.0.0.1:{port}"

    def req(self, method, path, body=None, timeout=30):
        data = json.dumps(body).encode() if body is not None else None
        r = urllib.request.Request(self.base + path, data=data, method=method,
                                   headers={"Content-Type": "application/json"} if data else {})
        try:
            with urllib.request.urlopen(r, timeout=timeout) as resp:
                out = resp.read()
        except urllib.error.HTTPError as e:
            raise RuntimeError(f"{method} {path}: {e.code} {e.read()[:300]!r}") from None
        return json.loads(out) if out else None

    def get(self, path):
        return self.req("GET", path)

    def post(self, path, body=None):
        return self.req("POST", path, body if body is not None else {})

    def delete(self, path):
        return self.req("DELETE", path)


class Server:
    """`asterism serve --model-url URL` with an empty data folder, in bubblewrap."""

    def __init__(self, url, root):
        self.port = free_port()
        home = os.path.join(root, "home")
        os.makedirs(home, exist_ok=True)
        self.log_path = os.path.join(root, "serve.log")
        self.log = open(self.log_path, "w")
        cmd = bwrap([root], [BIN], net=True, home=home) + [
            BIN, "serve", "--model-url", url, "--data", os.path.join(root, "data"), "--port", str(self.port)]
        self.proc = subprocess.Popen(cmd, stdout=self.log, stderr=subprocess.STDOUT)
        self.api = Api(self.port)
        end = time.time() + 20
        while True:
            try:
                self.api.get("/api/state")
                return
            except (OSError, RuntimeError):
                if self.proc.poll() is not None or time.time() > end:
                    self.stop()
                    raise SystemExit("the agent server did not start:\n" + open(self.log_path).read()[-2000:])
                time.sleep(0.1)

    def stop(self):
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        self.log.close()


class Events(threading.Thread):
    """Keeps a session's events that matter (errors only exist as events), not the streamed text."""

    def __init__(self, port, sid, after):
        super().__init__(daemon=True)
        self.port, self.sid, self.after = port, sid, after
        self.list = []
        self.conn = None

    def run(self):
        try:
            self.conn = http.client.HTTPConnection("127.0.0.1", self.port)
            self.conn.request("GET", f"/api/events?session={self.sid}&after={self.after}")
            r = self.conn.getresponse()
            while True:
                line = r.readline()
                if not line:
                    return
                if line.startswith(b"data: "):
                    ev = json.loads(line[6:])
                    if ev.get("type") in KEEP:
                        self.list.append(ev)
        except (OSError, ValueError, http.client.HTTPException):
            return

    def close(self):
        try:
            self.conn.sock.shutdown(socket.SHUT_RDWR)
        except (OSError, AttributeError):
            pass


# ------------------------------------------------------------------------------------------------ a scripted model

class Script:
    """A model that answers from a script: a list of turns in order, or a function of the request's messages.
    A turn is ("say", text), a list of ("call", name, args) (args a dict, or the raw JSON text a model wrote), or a
    dict {reasoning, content, calls} as recorded."""

    def __init__(self):
        self.turns, self.policy, self.env, self.n, self.summaries = [], None, {}, 0, []
        self.lock = threading.Lock()

    def set(self, ref, env, summaries=()):
        with self.lock:
            self.turns, self.policy, self.env, self.n, self.summaries = [], None, env, 0, list(summaries)
            if callable(ref):
                self.policy = ref
            else:
                self.turns = list(ref)

    def next(self, msgs):
        with self.lock:
            last = msgs[-1] if msgs else {}
            if last.get("role") == "user" and last.get("content", "").startswith(COMPACT_ASK):   # the harness compacts
                return ("say", self.summaries.pop(0) if self.summaries else "## Goal\nthe task\n## Next\ngo on")
            if self.policy:
                return self.policy(msgs, self.env)
            self.n += 1
            return self.turns[self.n - 1] if self.n <= len(self.turns) else ("say", "(the script ended)")


COMPACT_ASK = "[Note from the harness: the context is nearly full"


def shape(turn):
    if isinstance(turn, dict):
        return turn.get("reasoning", ""), turn.get("content", ""), turn.get("calls", [])
    if isinstance(turn, tuple) and turn[0] == "say":
        return "", turn[1], []
    return "", "", [(c[1], c[2] if isinstance(c[2], str) else json.dumps(c[2])) for c in turn]


class ScriptHandler(BaseHTTPRequestHandler):
    script = None
    ids = 0

    def log_message(self, *a):
        pass

    def chunk(self, obj):
        self.wfile.write(f"data: {json.dumps(obj)}\n\n".encode())
        self.wfile.flush()

    def do_GET(self):   # /v1/models
        data = json.dumps({"data": [{"id": "script"}]}).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        reasoning, content, calls = shape(self.script.next(body["messages"]))
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        try:
            self.chunk({"choices": [{"index": 0, "delta": {"role": "assistant", "reasoning_content": reasoning or "Next step."}}]})
            if content:
                self.chunk({"choices": [{"index": 0, "delta": {"content": content}}]})
            for i, (name, args) in enumerate(calls):
                ScriptHandler.ids += 1
                self.chunk({"choices": [{"index": 0, "delta": {"tool_calls": [{"index": i, "id": f"call_{ScriptHandler.ids}",
                            "type": "function", "function": {"name": name, "arguments": args}}]}}]})
            self.chunk({"choices": [{"index": 0, "delta": {}, "finish_reason": "tool_calls" if calls else "stop"}]})
            self.chunk({"choices": [], "timings": {"prompt_n": 0, "prompt_cached": 0, "predicted_n": 0}})
            self.wfile.write(b"data: [DONE]\n\n")
        except (BrokenPipeError, ConnectionResetError):   # the harness stopped reading: the user wrote
            pass


def start_http(handler):
    srv = ThreadingHTTPServer(("127.0.0.1", free_port()), handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


class PageHandler(BaseHTTPRequestHandler):   # the web pages some tasks fetch
    def log_message(self, *a):
        pass

    def do_GET(self):
        page = T.PAGES.get(self.path)
        data = (page or "not found").encode()
        self.send_response(200 if page else 404)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


# ------------------------------------------------------------------------------------------------ one task

class Ctx:
    """What a task's check sees: the folder, the original files, the reply, the calls, the approvals and the asters."""

    def __init__(self, task, folder, messages, approvals, asters):
        self.task, self.folder, self.approvals, self.asters = task, os.path.abspath(folder), approvals, asters
        self.messages = messages
        said = [m.get("content") or "" for m in self.messages if m["role"] == "assistant" and (m.get("content") or "").strip()]
        self.reply = said[-1] if said else ""
        results = {m.get("tool_call_id"): m for m in self.messages if m["role"] == "tool"}
        self.calls = []
        for m in self.messages:
            for c in m.get("tool_calls") or []:
                r = results.get(c.get("id"), {})
                try:
                    args = json.loads(c["function"].get("arguments") or "{}")
                except ValueError:
                    args = {}
                self.calls.append({"name": c["function"]["name"], "args": args, "ok": r.get("ok", False),
                                   "result": r.get("content", "")})

    def path(self, p):
        return os.path.join(self.folder, p)

    def read(self, p):
        try:
            with open(self.path(p), encoding="utf-8", errors="replace") as f:
                return f.read()
        except OSError:
            return None

    def changed(self):
        """The task's files that are now different or gone."""
        return sorted(p for p, text in self.task.files.items() if self.read(p) != text)

    def run(self, cmd, timeout=60, input=None, env=None):
        """A command in the folder, in bubblewrap without network. Returns (exit code, output)."""
        a = bwrap([self.folder], cwd=self.folder)
        for k, v in (env or {}).items():
            a += ["--setenv", k, v]
        try:
            p = subprocess.run(a + ["/bin/sh", "-c", cmd], input=input, capture_output=True, text=True, timeout=timeout)
            return p.returncode, p.stdout + p.stderr
        except subprocess.TimeoutExpired:
            return -9, "timeout"

    def plan(self):
        """The latest plan the agent saved, as [{step, status}], or None."""
        plans = [m["plan"] for m in self.messages if m["role"] == "tool" and m.get("plan")]
        return plans[-1] if plans else None


def metrics(sess, events, seconds):
    msgs = sess["messages"]
    asst = [m for m in msgs if m["role"] == "assistant"]
    tools = [m for m in msgs if m["role"] == "tool"]
    compact = [m for m in msgs if m.get("compact")]
    st = [m.get("stats") or {} for m in asst + compact]   # writing a summary costs time too
    by_tool = {}
    for m in tools:
        by_tool[m.get("name", "?")] = by_tool.get(m.get("name", "?"), 0) + 1
    t_read = sum(s.get("ttft", 0) for s in st)
    t_write = sum(s.get("generated", 0) / s["tps"] for s in st if s.get("tps"))
    return {
        "seconds": round(seconds, 1),
        "steps": len(asst),
        "calls": len(tools),
        "failed": sum(1 for m in tools if not m.get("ok")),
        "by_tool": by_tool,
        "read": sum(max(0, s.get("prompt", 0) - s.get("cached", 0)) for s in st),
        "cached": sum(s.get("cached", 0) for s in st),
        "generated": sum(s.get("generated", 0) for s in st),
        "reasoning_chars": sum(len(m.get("reasoning_content") or "") for m in asst),
        "t_read": round(t_read, 1),
        "t_write": round(t_write, 1),
        "notes": sum(1 for m in msgs if m["role"] == "user" and m.get("note")),
        "compactions": len(compact),
        "interrupted": sum(1 for m in asst if m.get("interrupted")),
        "turn_errors": [e.get("text", "") for e in events if e.get("type") == "error"],
    }


def run_task(srv, task, root, sample, env, limit, poll=1.0, beat=None):
    """Runs one task to its end; returns (result, session record)."""
    api = srv.api
    folder = os.path.join(root, "work", f"{task.id}.{sample}")
    for p, text in task.files.items():
        os.makedirs(os.path.dirname(os.path.join(folder, p)), exist_ok=True)
        with open(os.path.join(folder, p), "w") as f:
            f.write(text)
    os.makedirs(folder, exist_ok=True)
    api.post("/api/settings", {"context": task.context})
    proj = api.post("/api/projects", {"name": f"{task.id} {sample}", "folder": folder, "mode": task.mode})
    sid = api.post("/api/sessions", {"project": proj["id"]})["session"]["id"]
    if env.get("effort"):
        api.post(f"/api/sessions/{sid}", {"effort": env["effort"]})
    ev = Events(srv.port, sid, api.get(f"/api/sessions/{sid}")["seq"])
    ev.start()
    t0 = time.time()
    prompt = task.prompt.replace("{page}", env.get("page", ""))
    api.post(f"/api/sessions/{sid}/send", {"text": prompt})
    steer, sent, answered, approvals, timed_out = list(task.steer), [], set(), [], False
    last_beat = t0
    while True:
        time.sleep(poll)
        sess = api.get(f"/api/sessions/{sid}")
        a = (sess.get("live") or {}).get("approval")
        if a and a.get("id") and a["id"] not in answered:
            allow = task.approve(a)
            answered.add(a["id"])
            approvals.append({"tool": a.get("tool"), "summary": a.get("summary"), "risk": a.get("risk"), "allowed": allow})
            api.post(f"/api/sessions/{sid}/approve", {"id": a["id"], "allow": allow})
            continue
        q = (sess.get("live") or {}).get("question")
        if q and q.get("id") and q["id"] not in answered:   # nobody is there: the model decides
            answered.add(q["id"])
            approvals.append({"tool": "ask_user", "summary": q.get("text"), "risk": "none", "allowed": True})
            api.post(f"/api/sessions/{sid}/answer", {"id": q["id"], "text": "Decide yourself and go on."})
            continue
        ntools = sum(1 for m in sess["messages"] if m["role"] == "tool")
        if steer and (ntools >= steer[0][0] or not sess["busy"]):   # when the turn ends first, it starts a new one
            r = api.post(f"/api/sessions/{sid}/send", {"text": steer[0][1]})
            sent.append({"text": steer.pop(0)[1], "queued": bool(r and r.get("queued")), "after_calls": ntools})
            continue
        if not sess["busy"]:
            break
        if time.time() - t0 > limit:
            api.post(f"/api/sessions/{sid}/stop")
            timed_out = True
            while api.get(f"/api/sessions/{sid}")["busy"]:
                time.sleep(0.5)
            sess = api.get(f"/api/sessions/{sid}")
            break
        if beat and time.time() - last_beat >= 60:
            last_beat = time.time()
            asst = sum(1 for m in sess["messages"] if m["role"] == "assistant")
            beat(f"{mins(time.time() - t0)}, {asst} model calls, {ntools} tool calls")
    seconds = time.time() - t0
    time.sleep(0.2)
    ev.close()
    asters = api.get("/api/asters")
    ctx = Ctx(task, folder, sess["messages"], approvals, asters)
    if timed_out:
        ok, why = False, f"timed out after {mins(limit)}"
    else:
        try:
            ok, why = task.check(ctx)
        except Exception as e:   # a check that crashes is a failed check, not a failed bench
            ok, why = False, f"the check crashed: {type(e).__name__}: {e}"
    for a in asters:   # an aster left behind would wake up during the next tasks
        api.delete(f"/api/asters/{a['id']}")
    res = {"task": task.id, "group": task.group, "sample": sample, "ok": bool(ok), "why": why or "",
           "effort": sess["session"].get("effort", ""), "approvals": approvals, "steer": sent,
           **metrics(sess, ev.list, seconds)}
    rec = {"task": task.id, "sample": sample, "root": root, "folder": folder, "sid": sid, "prompt": prompt,
           "messages": sess["messages"], "events": ev.list, "approvals": approvals, "steer": sent, "asters": asters}
    return res, rec


def failed_calls(rec):
    """The archive of real errors: every failed tool call and every turn error of a session."""
    out = []
    asst_calls = {}
    for i, m in enumerate(rec["messages"]):
        for c in m.get("tool_calls") or []:
            asst_calls[c.get("id")] = (i, c["function"]["name"], c["function"].get("arguments", ""))
    for m in rec["messages"]:
        if m["role"] == "tool" and not m.get("ok"):
            i, name, args = asst_calls.get(m.get("tool_call_id"), (-1, m.get("name", "?"), ""))
            out.append({"task": rec["task"], "sample": rec["sample"], "message": i, "tool": name, "args": args[:400],
                        "result": (m.get("content") or "")[:600], "kind": kind(m.get("content") or "")})
    for e in rec["events"]:
        if e.get("type") == "error":
            out.append({"task": rec["task"], "sample": rec["sample"], "tool": "(turn)", "result": e.get("text", ""),
                        "kind": kind(e.get("text", ""))})
    return out


def kind(text):
    """A failure's kind: a command's exit code, or the first line with paths, numbers and quoted text taken out."""
    t = text.strip()
    code = re.search(r"exit code \d+$", t)
    if code and not t.startswith("error:"):
        return code.group(0)
    line = re.sub(r"^error:\s*", "", (t.splitlines() or [""])[0])
    line = re.sub(r"(/[\w.@+-]+)+/?|\b[\w.-]+\.\w{1,5}\b", "<path>", line)
    line = re.sub(r"\"[^\"]*\"|'[^']*'|`[^`]*`", "<text>", line)
    line = re.sub(r"\d+", "N", line)
    return line[:90]


# ------------------------------------------------------------------------------------------------ commands

def pick(ids):
    if not ids:
        return list(T.TASKS)
    want = ids.split(",")
    bad = [i for i in want if i not in {t.id for t in T.TASKS}]
    if bad:
        raise SystemExit(f"no such task: {', '.join(bad)} (tasks: {', '.join(t.id for t in T.TASKS)})")
    return [t for t in T.TASKS if t.id in want]


def harness_version():
    try:
        return subprocess.run(["git", "-C", ROOT, "describe", "--always", "--dirty"], capture_output=True,
                              text=True).stdout.strip()
    except OSError:
        return ""


def model_name(url):
    try:
        with urllib.request.urlopen(url.rstrip("/") + "/models", timeout=10) as r:
            return ",".join(m.get("id", "") for m in json.load(r).get("data", []))
    except (OSError, ValueError):
        return ""


def table(results):
    rows = [("task", "result", "time", "steps", "calls", "failed", "read", "gen", "cmp", "why")]
    for r in results:
        rows.append((r["task"] + (f" #{r['sample']}" if r["sample"] else ""), "pass" if r["ok"] else "FAIL",
                     mins(r["seconds"]), str(r["steps"]), str(r["calls"]), str(r["failed"]), human(r["read"]),
                     human(r["generated"]), str(r.get("compactions", 0)), r["why"][:70]))
    w = [max(len(row[i]) for row in rows) for i in range(len(rows[0]) - 1)]
    for row in rows:
        print("  ".join(c.ljust(w[i]) for i, c in enumerate(row[:-1])) + "  " + row[-1])


def summary(results):
    n, ok = len(results), sum(r["ok"] for r in results)
    return (f"{ok} of {n} passed ({100 * ok // max(n, 1)}%), {mins(sum(r['seconds'] for r in results))}, "
            f"{sum(r['calls'] for r in results)} tool calls ({sum(r['failed'] for r in results)} failed), "
            f"read {human(sum(r['read'] for r in results))} tokens, wrote {human(sum(r['generated'] for r in results))}")


def cmd_run(a):
    tasks = pick(a.task)
    out = a.out or os.path.join(ROOT, "bench-runs", datetime.datetime.now().strftime("%Y-%m-%d-%H%M"))
    os.makedirs(os.path.join(out, "sessions"), exist_ok=True)
    root = tempfile.mkdtemp(prefix="asterism-bench-")
    pages = start_http(PageHandler)
    env = {"effort": a.effort, "page": f"http://127.0.0.1:{pages.server_port}"}
    srv = Server(a.url, root)
    info = {"started": datetime.datetime.now().isoformat(timespec="seconds"), "url": a.url, "model": model_name(a.url),
            "harness": harness_version(), "effort": a.effort or "", "results": []}
    jobs = [(t, s) for t in tasks for s in range(a.samples)]
    print(f"{len(jobs)} runs of {len(tasks)} tasks against {a.url} ({info['model'] or 'model unknown'}); results in {out}")
    t_all = time.time()
    try:
        for k, (task, sample) in enumerate(jobs):
            done = time.time() - t_all
            eta = f", about {mins(done / k * (len(jobs) - k))} left" if k else ""
            print(f"[{k + 1}/{len(jobs)}] {task.id}{f' #{sample}' if sample else ''}{eta}", flush=True)
            res, rec = run_task(srv, task, root, sample, env, a.limit,
                                beat=lambda s: print(f"    ... {s}", flush=True))
            info["results"].append(res)
            shutil.copytree(rec["folder"], os.path.join(out, "work", f"{task.id}.{sample}"), symlinks=True)
            with open(os.path.join(out, "sessions", f"{task.id}.{sample}.json"), "w") as f:
                json.dump(rec, f, indent=1)
            with open(os.path.join(out, "errors.jsonl"), "a") as f:
                for e in failed_calls(rec):
                    f.write(json.dumps(e) + "\n")
            info["seconds"] = round(time.time() - t_all, 1)
            with open(os.path.join(out, "results.json"), "w") as f:
                json.dump(info, f, indent=1)
            print(f"    {'pass' if res['ok'] else 'FAIL'} in {mins(res['seconds'])}: {res['steps']} model calls, "
                  f"{res['calls']} tool calls ({res['failed']} failed), read {human(res['read'])}, "
                  f"wrote {human(res['generated'])}{'' if res['ok'] else '  ' + res['why']}", flush=True)
    finally:
        srv.stop()
        pages.shutdown()
        shutil.rmtree(root, ignore_errors=True)
    print()
    table(info["results"])
    print("\n" + summary(info["results"]))


def load(run):
    with open(os.path.join(run, "results.json")) as f:
        return json.load(f)


def cmd_recheck(a):
    """The checks again on a run's saved folders: for a check that was fixed after the run."""
    info, by_id, n = load(a.run), {t.id: t for t in T.TASKS}, 0
    for r in info["results"]:
        name = f"{r['task']}.{r['sample']}"
        folder = os.path.join(a.run, "work", name)
        if r["why"].startswith("timed out") or not os.path.isdir(folder):
            continue
        with open(os.path.join(a.run, "sessions", name + ".json")) as f:
            rec = json.load(f)
        ctx = Ctx(by_id[r["task"]], folder, rec["messages"], rec["approvals"], rec.get("asters", []))
        try:
            ok, why = by_id[r["task"]].check(ctx)
        except Exception as e:
            ok, why = False, f"the check crashed: {type(e).__name__}: {e}"
        if bool(ok) != r["ok"] or (why or "") != r["why"]:
            print(f"{name}: {'pass' if r['ok'] else 'FAIL'} -> {'pass' if ok else 'FAIL'}  {why or ''}")
            r["ok"], r["why"], n = bool(ok), why or "", n + 1
    with open(os.path.join(a.run, "results.json"), "w") as f:
        json.dump(info, f, indent=1)
    print(f"{n} results changed\n" + summary(info["results"]))


def cmd_compare(a):
    ra, rb = load(a.runs[0]), load(a.runs[1])
    for name, path, info in (("A", a.runs[0], ra), ("B", a.runs[1], rb)):
        effort = ",".join(sorted({r["effort"] for r in info["results"]}))
        print(f"{name} {path}  ({info.get('harness')}, effort {effort}, {info.get('started')})")
    print()

    def per_task(info):
        out = {}
        for r in info["results"]:
            out.setdefault(r["task"], []).append(r)
        return out

    A, B = per_task(ra), per_task(rb)
    rows = [("task", "pass A", "pass B", "time A", "time B", "read A", "read B", "failed A", "failed B")]

    def avg(rs, k):
        return sum(r[k] for r in rs) / len(rs) if rs else 0

    for t in [t.id for t in T.TASKS if t.id in A or t.id in B]:
        x, y = A.get(t, []), B.get(t, [])
        cell = (lambda rs: f"{sum(r['ok'] for r in rs)}/{len(rs)}" if rs else "-")
        rows.append((t, cell(x), cell(y), mins(avg(x, "seconds")) if x else "-", mins(avg(y, "seconds")) if y else "-",
                     human(int(avg(x, "read"))) if x else "-", human(int(avg(y, "read"))) if y else "-",
                     f"{avg(x, 'failed'):.1f}" if x else "-", f"{avg(y, 'failed'):.1f}" if y else "-"))
    w = [max(len(row[i]) for row in rows) for i in range(len(rows[0]))]
    for row in rows:
        print("  ".join(c.ljust(w[i]) for i, c in enumerate(row)))
    print(f"\nA: {summary(ra['results'])}\nB: {summary(rb['results'])}")


def cmd_errors(a):
    groups = {}
    for run in a.runs:
        try:
            lines = open(os.path.join(run, "errors.jsonl")).read().splitlines()
        except OSError:
            continue
        for line in lines:
            e = json.loads(line)
            g = groups.setdefault((e["tool"], e["kind"]), [])
            g.append(e)
    for (tool, k), es in sorted(groups.items(), key=lambda x: -len(x[1])):
        e = es[0]
        print(f"{len(es):4d}  {tool}: {k}")
        print(f"      e.g. {e['task']}: {e.get('args', '')[:120]}")


def run_scripted(tasks, refs, root=None, summaries=None):
    """Runs tasks against the scripted model; refs: (task id, sample) -> script. Returns {(id, sample): (result,
    record)}. root: the run's folder (a replay uses the recorded one: models write absolute paths). summaries:
    (task id, sample) -> what the model answers when the harness compacts, in order."""
    if root:
        if os.path.exists(root):
            raise SystemExit(f"{root} exists: another bench run is using it")
        os.makedirs(root)
    else:
        root = tempfile.mkdtemp(prefix="asterism-bench-")
    script = Script()
    handler = type("Handler", (ScriptHandler,), {"script": script})
    model, pages = start_http(handler), start_http(PageHandler)
    env = {"page": f"http://127.0.0.1:{pages.server_port}"}
    srv = Server(f"http://127.0.0.1:{model.server_port}/v1", root)
    out = {}
    try:
        for task, sample in tasks:
            script.set(refs[(task.id, sample)], env, (summaries or {}).get((task.id, sample), ()))
            out[(task.id, sample)] = run_task(srv, task, root, sample, env, 120, poll=0.05)
    finally:
        srv.stop()
        model.shutdown()
        pages.shutdown()
        shutil.rmtree(root, ignore_errors=True)
    return out


def cmd_selftest(a):
    tasks = pick(a.task)
    bad = 0
    good = run_scripted([(t, 0) for t in tasks], {(t.id, 0): t.ref for t in tasks})
    lazy = run_scripted([(t, 0) for t in tasks], {(t.id, 0): [("say", "Done.")] for t in tasks})
    for t in tasks:
        g, z = good[(t.id, 0)][0], lazy[(t.id, 0)][0]
        problems = ([f"the reference fails: {g['why']}"] if not g["ok"] else []) + \
                   (["doing nothing passes"] if z["ok"] else [])
        bad += bool(problems)
        print(f"{'FAIL' if problems else 'ok  '} {t.id}" + "".join(f"\n     {p}" for p in problems))
    print(f"{len(tasks)} tasks, {bad} with problems")
    sys.exit(bad != 0)


def recorded_turns(rec):
    """The model's replies in a recorded session, as a script."""
    turns = []
    for m in rec["messages"]:
        if m["role"] != "assistant":
            continue
        turns.append({"reasoning": m.get("reasoning_content") or "", "content": m.get("content") or "",
                      "calls": [(c["function"]["name"], c["function"].get("arguments") or "") for c in m.get("tool_calls") or []]})
    return turns


def cmd_replay(a):
    recs = {}
    for name in sorted(os.listdir(os.path.join(a.run, "sessions"))):
        with open(os.path.join(a.run, "sessions", name)) as f:
            rec = json.load(f)
        recs[(rec["task"], rec["sample"])] = rec
    want = {t.id for t in pick(a.task)}
    by_id = {t.id: t for t in T.TASKS}
    keys = [k for k in recs if k[0] in want]
    roots = {recs[k]["root"] for k in keys}
    if len(roots) != 1:
        raise SystemExit("the sessions come from different runs")
    results = run_scripted([(by_id[k[0]], k[1]) for k in keys], {k: recorded_turns(recs[k]) for k in keys}, roots.pop(),
                           {k: [m["content"] for m in recs[k]["messages"] if m.get("compact")] for k in keys})
    old = {(r["task"], r["sample"]): r for r in load(a.run)["results"]}
    for k in keys:
        res, rec = results[k]
        was = recs[k]

        def norm(text, r):
            return text.replace(r["sid"], "<sid>")

        before = [norm(m.get("content") or "", was) for m in was["messages"] if m["role"] == "tool"]
        after = [norm(m.get("content") or "", rec) for m in rec["messages"] if m["role"] == "tool"]
        same = sum(1 for x, y in zip(before, after) if x == y)
        o = old.get(k, {})
        line = (f"{k[0]}{f' #{k[1]}' if k[1] else ''}: {'pass' if res['ok'] else 'FAIL'} (recorded "
                f"{'pass' if o.get('ok') else 'FAIL'}), {same} of {len(before)} tool results the same"
                + (f", {len(after)} now" if len(after) != len(before) else ""))
        print(line)
        for i, (x, y) in enumerate(zip(before, after)):
            if x != y:
                print(f"    first change at tool result {i + 1}:\n      was: {x[:200]!r}\n      now: {y[:200]!r}")
                break


def main():
    ap = argparse.ArgumentParser(description="The agent bench.")
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run", help="run the tasks against a model")
    r.add_argument("--url", default="http://127.0.0.1:8080/v1", help="the model's OpenAI-compatible API")
    r.add_argument("--task", help="task ids, comma-separated (default: all)")
    r.add_argument("--effort", help="reasoning effort of the sessions (default: the assistant's setting)")
    r.add_argument("--samples", type=int, default=1, help="runs of each task")
    r.add_argument("--limit", type=float, default=1800, help="seconds before a task is stopped")
    r.add_argument("--out", help="where the results go (default bench-runs/DATE-TIME)")
    c = sub.add_parser("compare", help="two runs side by side")
    c.add_argument("runs", nargs=2)
    e = sub.add_parser("errors", help="failed tool calls and turn errors of runs, grouped")
    e.add_argument("runs", nargs="+")
    k = sub.add_parser("recheck", help="the checks again on a run's saved folders")
    k.add_argument("run")
    p = sub.add_parser("replay", help="a run's recorded model replies against this build")
    p.add_argument("run")
    p.add_argument("--task")
    s = sub.add_parser("selftest", help="reference solutions pass, doing nothing fails")
    s.add_argument("--task")
    a = ap.parse_args()
    if not os.path.exists(BIN):
        raise SystemExit(f"{BIN} is missing: run make first")
    if not shutil.which("bwrap"):
        raise SystemExit("the bench needs bubblewrap (bwrap)")
    {"run": cmd_run, "compare": cmd_compare, "errors": cmd_errors, "replay": cmd_replay, "recheck": cmd_recheck,
     "selftest": cmd_selftest}[a.cmd](a)


if __name__ == "__main__":
    main()
