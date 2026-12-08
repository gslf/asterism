#!/usr/bin/env python3
"""End-to-end test of the agent: the real `asterism serve`, a fake OpenAI-compatible model and a fake Telegram Bot API.

    make asterism && python3 tests/agent_e2e.py

No engine is loaded (--model-url points at the fake model). Everything runs in a temporary folder on free ports.
"""
import http.client
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "asterism")
TOKEN = "123:TEST"
OWNER = 4242

failures = 0
checks = 0


def check(cond, what):
    global failures, checks
    checks += 1
    if not cond:
        failures += 1
        print(f"  FAIL {what}")
    return cond


def wait_for(fn, timeout=15, what="condition"):
    end = time.time() + timeout
    while time.time() < end:
        v = fn()
        if v:
            return v
        time.sleep(0.05)
    check(False, f"timed out waiting for {what}")
    return None


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


# ------------------------------------------------------------------------------------------------ fake model

class Model:
    """Answers from a script keyed on the last user message; records every request."""
    requests = []
    lock = threading.Lock()


def last_user_text(msgs):   # without the session context the agent puts in front of the first message
    for m in reversed(msgs):
        if m["role"] == "user":
            return re.sub(r"^\[Session context:[^\n]*\]\n(\[[^\n]*\]\n)?\n", "", m.get("content", ""))
    return ""


NOTE = "[Note from the harness"


def turn_text(msgs):   # the user message that started the turn (notes from the harness do not)
    for m in reversed(msgs):
        if m["role"] == "user" and not m.get("content", "").startswith(NOTE):
            return last_user_text([m])
    return ""


PLAN = [{"step": "first", "status": "in_progress"}, {"step": "second", "status": "pending"}]


class ModelHandler(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def chunk(self, delta=None, finish=None, extra=None):
        obj = {"choices": [{"index": 0, "delta": delta or {}, "finish_reason": finish}]}
        if extra:
            obj.update(extra)
        self.wfile.write(f"data: {json.dumps(obj)}\n\n".encode())
        self.wfile.flush()

    def call(self, name, args):
        a = json.dumps(args)
        self.chunk({"tool_calls": [{"index": 0, "id": "call_x1", "type": "function", "function": {"name": name, "arguments": ""}}]})
        self.chunk({"tool_calls": [{"index": 0, "function": {"arguments": a[: len(a) // 2]}}]})   # arguments in pieces
        self.chunk({"tool_calls": [{"index": 0, "function": {"arguments": a[len(a) // 2:]}}]})
        return "tool_calls"

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        with Model.lock:
            Model.requests.append(body)
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        msgs = body["messages"]
        text = last_user_text(msgs)
        try:
            self.chunk({"role": "assistant", "reasoning_content": "Let me think. "})
            if msgs[-1]["role"] == "tool":
                finish = "stop"
                self.chunk({"content": "Done: " + msgs[-1]["content"][:60]})
            elif text.startswith(NOTE) and "make a plan" in turn_text(msgs):   # told to finish: it does
                finish = self.call("plan", {"steps": [dict(s, status="completed") for s in PLAN]})
            elif text.startswith(NOTE):   # the stubborn one does not
                finish = "stop"
                self.chunk({"content": "No."})
            elif "make a plan" in text or "stubborn plan" in text:
                finish = self.call("plan", {"steps": PLAN})
            elif "run sleep" in text:
                finish = self.call("run_command", {"command": "sleep 2; echo slept"})
            elif "write hello" in text:
                finish = self.call("write_file", {"path": "hello.txt", "content": "hi there\n"})
            elif "run echo" in text:
                finish = self.call("run_command", {"command": "echo approved-run"})
            elif "notify me" in text:
                finish = self.call("notify", {"text": "ping from aster"})
            elif "slow" in text:
                for i in range(150):
                    self.chunk({"content": f"w{i} "})
                    time.sleep(0.2)
                finish = "stop"
            else:
                finish = "stop"
                self.chunk({"content": "Hello! You said: "})
                self.chunk({"content": text[:80]})
            self.chunk({}, finish, {"timings": {"prompt_n": 100, "prompt_cached": 60, "predicted_n": 7,
                                                "predicted_per_second": 9.5, "ttft_ms": 250}})
            self.wfile.write(b"data: [DONE]\n\n")
        except (BrokenPipeError, ConnectionResetError):
            pass


# ------------------------------------------------------------------------------------------------ fake Telegram

class Telegram:
    cv = threading.Condition()
    updates = []        # waiting to be fetched
    sent = []           # (method, body) of every call the bot made
    next_update = 1
    next_message = 100

    @classmethod
    def push(cls, **update):
        with cls.cv:
            update["update_id"] = cls.next_update
            cls.next_update += 1
            cls.updates.append(update)
            cls.cv.notify_all()

    @classmethod
    def message(cls, text=None, sender=OWNER, **more):
        msg = {"message_id": 1, "from": {"id": sender}, "chat": {"id": sender, "type": "private"}, **more}
        if text is not None:
            msg["text"] = text
        cls.push(message=msg)

    @classmethod
    def calls(cls, method):
        with cls.cv:
            return [b for m, b in cls.sent if m == method]

    @classmethod
    def texts(cls):
        return [b.get("text", "") for b in cls.calls("sendMessage") + cls.calls("editMessageText")]


class TelegramHandler(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def answer(self, obj, raw=None):
        data = raw if raw is not None else json.dumps(obj).encode()
        try:
            self.send_response(200)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        except (BrokenPipeError, ConnectionResetError):   # the bot stopped while waiting for updates
            pass

    def do_GET(self):   # file downloads
        check(self.path.startswith(f"/file/bot{TOKEN}/"), "file download carries the token in the path")
        self.answer(None, b"content sent from the phone\n")

    def do_POST(self):
        prefix = f"/bot{TOKEN}/"
        check(self.path.startswith(prefix), f"Telegram call to {self.path}")
        method = self.path[len(prefix):]
        n = int(self.headers.get("Content-Length") or 0)
        body = json.loads(self.rfile.read(n) or b"{}")
        if method == "getUpdates":
            with Telegram.cv:
                Telegram.updates = [u for u in Telegram.updates if u["update_id"] >= body.get("offset", 0)]
                if not Telegram.updates:
                    Telegram.cv.wait(1.0)
                ups = list(Telegram.updates)
            return self.answer({"ok": True, "result": ups})
        with Telegram.cv:
            Telegram.sent.append((method, body))
            Telegram.next_message += 1
            mid = Telegram.next_message
        if method == "getMe":
            return self.answer({"ok": True, "result": {"id": 1, "is_bot": True, "username": "fake_bot"}})
        if method == "getFile":
            return self.answer({"ok": True, "result": {"file_id": body["file_id"], "file_path": "docs/" + body["file_id"]}})
        self.answer({"ok": True, "result": {"message_id": mid} if method == "sendMessage" else True})


# ------------------------------------------------------------------------------------------------ the agent API

class Api:
    def __init__(self, port):
        self.port = port
        self.base = f"http://127.0.0.1:{port}"

    def req(self, method, path, body=None, raw=None, headers=None, expect=200):
        data = raw if raw is not None else (json.dumps(body).encode() if body is not None else None)
        r = urllib.request.Request(self.base + path, data=data, method=method, headers=headers or {})
        try:
            with urllib.request.urlopen(r, timeout=20) as resp:
                status, out = resp.status, resp.read()
        except urllib.error.HTTPError as e:
            status, out = e.code, e.read()
        check(status == expect, f"{method} {path} answered {status}, expected {expect}: {out[:200]!r}")
        try:
            return json.loads(out)
        except ValueError:
            return out

    def get(self, path, **kw):
        return self.req("GET", path, **kw)

    def post(self, path, body=None, **kw):
        return self.req("POST", path, body if body is not None else {}, **kw)

    def session(self, sid):
        return self.get(f"/api/sessions/{sid}")

    def idle(self, sid, timeout=20):
        return wait_for(lambda: (lambda s: s if not s["busy"] else None)(self.session(sid)), timeout, f"session {sid} to finish")

    def approval(self, sid):
        return wait_for(lambda: ((self.session(sid).get("live") or {}).get("approval")), 15, "an approval")

    def events(self, sid, after=0, secs=1.0):   # the session's events so far (the stream is read for secs)
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=secs)
        c.request("GET", f"/api/events?session={sid}&after={after}")
        r, out = c.getresponse(), b""
        try:
            while True:
                b = r.read1(65536)
                if not b:
                    break
                out += b
        except TimeoutError:
            pass
        c.close()
        return [json.loads(line[6:]) for line in out.decode().splitlines() if line.startswith("data: ")]


# ------------------------------------------------------------------------------------------------ the tests

def test_security(api):
    print("security")
    api.get("/api/state", headers={"Origin": "http://evil.example"}, expect=403)
    api.get("/api/state", headers={"Host": "evil.example"}, expect=403)
    api.req("OPTIONS", "/api/state", expect=403)
    st = api.get("/api/state", headers={"Origin": api.base})
    check(st["projects"][0]["id"] == "chat", "Chat is the first project")
    check(not st["engine"], "no engine with --model-url")


def test_project_and_tools(api, tmp):
    print("project, session, tool call")
    folder = os.path.join(tmp, "proj")
    p = api.post("/api/projects", {"name": "Demo", "folder": folder, "mode": "auto"})
    check(os.path.isdir(folder), "the project folder was made")
    api.post("/api/projects", {"name": "Bad", "folder": "/no/such/parent/x"}, expect=400)
    api.post("/api/projects/chat", {"name": "Chat", "folder": tmp}, expect=400)
    s = api.post("/api/sessions", {"project": p["id"]})
    sid = s["session"]["id"]
    check(s["workdir"] == folder and s["session"]["mode"] == "auto", "the session works in the project folder")
    api.post(f"/api/sessions/{sid}", {"effort": "high"})
    n0 = len(Model.requests)
    api.post(f"/api/sessions/{sid}/send", {"text": "please write hello"})
    s = api.idle(sid)
    roles = [m["role"] for m in s["messages"]]
    check(roles == ["user", "assistant", "tool", "assistant"], f"messages {roles}")
    check(open(os.path.join(folder, "hello.txt")).read() == "hi there\n", "write_file made the file")
    tool = s["messages"][2]
    check(tool["ok"] and "created" in tool["content"], "the tool result")
    last = s["messages"][3]
    check(last["content"].startswith("Done: created") and last["stats"]["generated"] == 7, "the final reply and its stats")
    check(s["session"]["title"].startswith("please write hello"), "the title comes from the first message")
    reqs = Model.requests[n0:]
    check(len(reqs) == 2, "two model calls")
    first = reqs[0]
    check(first["stream"] and first["reasoning_effort"] == "high" and len(first["tools"]) == 12, "request shape")
    check(first["messages"][1]["content"].startswith("[Session context: project Demo, work folder " + folder),
          "the first message starts with the session's context")
    check(reqs[1]["messages"][:2] == first["messages"][:2], "the prompt only grows at the end")
    check(reqs[1]["messages"][2].get("reasoning_content") == "Let me think. ", "reasoning goes back to the model")
    check(reqs[1]["messages"][3]["tool_call_id"] == "call_x1", "the tool result names its call")
    return p, sid


def test_approvals(api, sid):
    print("approvals")
    api.post(f"/api/sessions/{sid}", {"mode": "manual"})
    api.post(f"/api/sessions/{sid}/send", {"text": "run echo"})
    a = api.approval(sid)
    check(a and "echo approved-run" in a["summary"], "the approval shows the command")
    api.post(f"/api/sessions/{sid}/approve", {"id": "nope", "allow": True}, expect=404)
    api.post(f"/api/sessions/{sid}/approve", {"id": a["id"], "allow": True})
    s = api.idle(sid)
    check("approved-run" in s["messages"][-2]["content"] and s["messages"][-2]["ok"], "the allowed command ran")

    api.post(f"/api/sessions/{sid}/send", {"text": "run echo"})
    a = api.approval(sid)
    api.post(f"/api/sessions/{sid}/approve", {"id": a["id"], "allow": False})
    s = api.idle(sid)
    check("did not allow" in s["messages"][-2]["content"] and not s["messages"][-2]["ok"], "the denied command did not run")

    api.post(f"/api/sessions/{sid}", {"mode": "auto"})   # auto asks for commands too
    api.post(f"/api/sessions/{sid}/send", {"text": "run echo"})
    a = api.approval(sid)
    api.post(f"/api/sessions/{sid}/stop")
    s = api.idle(sid, 10)
    check("stopped by the user" in s["messages"][-1]["content"] or "stopped" in json.dumps(s["messages"][-2:]),
          "stopping while waiting for an OK")
    api.post(f"/api/sessions/{sid}", {"mode": "full"})
    api.post(f"/api/sessions/{sid}/send", {"text": "run echo"})
    s = api.idle(sid)
    check("approved-run" in s["messages"][-2]["content"], "full mode runs without asking")


def test_stop(api, sid):
    print("stop")
    api.post(f"/api/sessions/{sid}/send", {"text": "be slow"})
    wait_for(lambda: (api.session(sid).get("live") or {}).get("content"), 10, "streaming text")
    live = api.session(sid)["live"]
    check(live["content"].startswith("w0"), "live text while streaming")
    t0 = time.time()
    api.post(f"/api/sessions/{sid}/stop")
    s = api.idle(sid, 5)
    check(time.time() - t0 < 3, "stop is quick")
    check(s and s["messages"][-1]["role"] == "assistant" and s["messages"][-1]["content"].startswith("w0"),
          "the partial reply is kept")


def test_plan(api, sid):
    print("plan")
    seq = api.session(sid)["seq"]
    api.post(f"/api/sessions/{sid}/send", {"text": "make a plan"})
    s = api.idle(sid)
    turn = s["messages"][[i for i, m in enumerate(s["messages"]) if m.get("content") == "make a plan"][-1]:]
    roles = ["note" if m.get("note") else m["role"] for m in turn]
    check(roles == ["user", "assistant", "tool", "assistant", "note", "assistant", "tool", "assistant"],
          f"stopped with steps left, it is told to go on: {roles}")
    check(turn[2]["plan"] == PLAN and turn[2]["content"] == "Plan saved: 0 of 2 steps done. Now: first", "the plan saved")
    check(turn[4]["content"].startswith(NOTE) and "1. first; 2. second" in turn[4]["content"], "the note names the steps left")
    check([x["status"] for x in turn[6]["plan"]] == ["completed", "completed"], "then every step is done")
    check(not any(e["type"] == "error" for e in api.events(sid, seq)), "no error")

    seq = api.session(sid)["seq"]
    api.post(f"/api/sessions/{sid}/send", {"text": "stubborn plan"})
    s = api.idle(sid)
    turn = s["messages"][[i for i, m in enumerate(s["messages"]) if m.get("content") == "stubborn plan"][-1]:]
    check(sum(1 for m in turn if m.get("note")) == 3 and turn[-1]["content"] == "No.", "three notes, then it gives up")
    errors = [e["text"] for e in api.events(sid, seq) if e["type"] == "error"]
    check(errors == ["the plan was left unfinished: 2 of 2 steps not done"], f"and says so: {errors}")


def test_steer(api, sid):
    print("steering")
    # while the model writes: the reply is cut, the messages go in, in order
    api.post(f"/api/sessions/{sid}/send", {"text": "be slow"})
    wait_for(lambda: (api.session(sid).get("live") or {}).get("content"), 10, "streaming text")
    t0 = time.time()
    r = api.post(f"/api/sessions/{sid}/send", {"text": "change course"})
    check(r == {"ok": True, "queued": True}, f"the message waits for the next step: {r}")
    api.post(f"/api/sessions/{sid}/send", {"text": "and be brief"})
    s = api.idle(sid, 10)
    check(time.time() - t0 < 5, "the model reads it at once")
    tail = s["messages"][-4:]
    check(tail[0]["role"] == "assistant" and tail[0].get("interrupted") and tail[0]["content"].startswith("w0")
          and "error" not in tail[0], "the cut reply is kept, marked")
    check([(m["content"], m.get("steer")) for m in tail[1:3]] == [("change course", True), ("and be brief", True)],
          "the messages, in order")
    check(tail[3]["content"] == "Hello! You said: and be brief", "the model answers them")
    check(not s["live"], "the turn is over")

    # while a call waits for an OK: the call is not run, its result comes first
    api.post(f"/api/sessions/{sid}", {"mode": "auto"})
    api.post(f"/api/sessions/{sid}/send", {"text": "run echo"})
    api.approval(sid)
    api.post(f"/api/sessions/{sid}/send", {"text": "never mind"})
    s = api.idle(sid)
    tail = s["messages"][-4:]
    check([m["role"] for m in tail] == ["assistant", "tool", "user", "assistant"], "call, result, message, answer")
    check("not run" in tail[1]["content"] and not tail[1]["ok"], f"the call did not run: {tail[1]['content']}")
    check(tail[3]["content"] == "Hello! You said: never mind", "the answer")

    # while a command runs: it finishes, then the message goes in
    api.post(f"/api/sessions/{sid}", {"mode": "full"})
    api.post(f"/api/sessions/{sid}/send", {"text": "run sleep"})
    wait_for(lambda: any(c["state"] == "running" for c in (api.session(sid).get("live") or {}).get("calls", [])), 10,
             "the command running")
    api.post(f"/api/sessions/{sid}/send", {"text": "after the sleep"})
    check(api.session(sid)["live"]["queued"][0]["content"] == "after the sleep", "the snapshot has the waiting message")
    s = api.idle(sid)
    tail = s["messages"][-3:]
    check(tail[0]["role"] == "tool" and tail[0]["ok"] and "slept" in tail[0]["content"], "the command finished")
    check(tail[1]["content"] == "after the sleep" and tail[2]["content"] == "Hello! You said: after the sleep",
          "then the message and its answer")


def test_files(api, sid):
    print("attachments")
    api.post(f"/api/sessions/{sid}/files?name=notes.txt", raw=b"line one\nline two\n")
    api.post(f"/api/sessions/{sid}/files?name=..", raw=b"x", expect=400)
    api.post(f"/api/sessions/{sid}/files?name=a%2Fb", raw=b"x", expect=400)
    files = api.get(f"/api/sessions/{sid}/files")
    check(files == [{"name": "notes.txt", "size": 18}], f"file list {files}")
    check(api.get(f"/api/sessions/{sid}/files/notes.txt") == b"line one\nline two\n", "download")
    api.post(f"/api/sessions/{sid}/send", {"text": "look at it", "files": ["notes.txt"]})
    s = api.idle(sid)
    user = [m for m in s["messages"] if m["role"] == "user"][-1]["content"]
    check("notes.txt" in user and s["files_dir"] in user, "the message names the attachment and where it is")
    api.req("DELETE", f"/api/sessions/{sid}/files/notes.txt")
    check(api.get(f"/api/sessions/{sid}/files") == [], "file deleted")


def test_cli(api, folder, port):
    print("asterism chat")
    r = subprocess.run([BIN, "chat", "--url", api.base, "say hi from the terminal"], cwd=folder,
                       capture_output=True, text=True, timeout=30)
    check(r.returncode == 0, f"chat exit code {r.returncode}: {r.stderr[-300:]}")
    check("Hello! You said: say hi from the terminal" in r.stdout, f"chat output: {r.stdout[-300:]}")
    r = subprocess.run([BIN, "chat", "--url", api.base, "make a plan"], cwd=folder, capture_output=True, text=True, timeout=30)
    out = re.sub(r"\x1b\[[0-9;]*m", "", r.stdout)
    check("▸ first" in out and "○ second" in out and "plan not finished" in out and "plan 2/2" in out,
          f"the plan in the terminal: {out[-400:]}")
    check('"steps"' not in out, "not its arguments")
    st = api.get("/api/state")
    demo = [p for p in st["projects"] if p["name"] == "Demo"][0]
    titles = [s["title"] for s in api.get(f"/api/sessions?project={demo['id']}")]
    check(any(t.startswith("say hi from the terminal") for t in titles), "the chat went to the project of the folder")


def test_telegram(api):
    print("telegram")
    st = api.post("/api/settings", {"telegram_token": TOKEN})
    st = wait_for(lambda: (lambda s: s if s["telegram"]["bot"] == "fake_bot" else None)(api.get("/api/state")), 10, "getMe")
    code = st["telegram"]["pair_code"]
    check(len(code) == 6 and not st["telegram"]["paired"], "a pair code is shown")
    Telegram.message("/pair 000000x", sender=777)
    wait_for(lambda: any("not paired" in t for t in Telegram.texts()), 10, "the refusal of a wrong code")
    Telegram.message(f"/pair {code}")
    wait_for(lambda: api.get("/api/state")["telegram"]["paired"], 10, "pairing")
    check(api.get("/api/state")["telegram"]["pair_code"] == "", "no code once paired")

    Telegram.message("hello from the phone", sender=999)   # a stranger: ignored
    Telegram.message("hello from the phone")
    wait_for(lambda: any("Hello! You said: hello from the phone" in t for t in Telegram.texts()), 15, "the answer on Telegram")
    check(all(b["chat_id"] == OWNER for b in Telegram.calls("sendMessage")[1:]), "only the owner gets messages")
    wait_for(lambda: any(t.startswith("✓ Done") for t in Telegram.texts()), 10, "the status message")

    Telegram.message(document={"file_id": "F1", "file_name": "report.txt"})
    wait_for(lambda: any("Saved" in t for t in Telegram.texts()), 10, "the file saved")
    sid = json.load(open(os.path.join(DATA, "settings.json")))["telegram_session"]
    check(open(os.path.join(DATA, "sessions", sid, "files", "report.txt")).read() == "content sent from the phone\n",
          "the file is in the session's folder")

    Telegram.message("/mode manual")
    Telegram.message("run echo")
    kb = wait_for(lambda: [b for b in Telegram.calls("sendMessage") if "reply_markup" in b], 15, "Allow/Deny buttons")
    data = kb[0]["reply_markup"]["inline_keyboard"][0][0]["callback_data"] if kb else ""
    check(data.startswith("y:"), "the Allow button")
    Telegram.push(callback_query={"id": "cb1", "from": {"id": OWNER}, "data": data})
    wait_for(lambda: Telegram.calls("answerCallbackQuery"), 10, "the button answered")
    check(Telegram.calls("answerCallbackQuery")[0]["text"] == "Allowed", "allowed from the phone")
    wait_for(lambda: any("Done: approved-run" in t for t in Telegram.texts()), 15, "the command result on Telegram")
    Telegram.message("/status")
    wait_for(lambda: any(t.startswith("Project: Chat") for t in Telegram.texts()), 10, "/status")


def test_asters(api, project):
    print("asters")
    api.post("/api/asters", {"name": "bad", "schedule": "now and then", "prompt": "x"}, expect=400)
    flag = os.path.join(DATA, "flag.txt")
    open(flag, "w").write("one\n")
    a = api.post("/api/asters", {"name": "Watch", "project": project["id"], "schedule": "every day at 07:00",
                                 "check": f"cat {flag}", "when": "changes", "mode": "auto", "prompt": "notify me"})
    check(a["next_run"] > time.time(), "the next run is planned")

    def runs():
        return [s for s in api.get(f"/api/sessions?project={project['id']}") if s.get("aster") == a["id"]]

    def run_now(expect_runs):
        before = api.get("/api/asters")
        last = [x for x in before if x["id"] == a["id"]][0]["last_run"]
        api.post(f"/api/asters/{a['id']}/run")
        wait_for(lambda: [x for x in api.get("/api/asters") if x["id"] == a["id"]][0]["last_run"] > last, 10, "the run")
        wait_for(lambda: len(runs()) == expect_runs and all(not api.session(s["id"])["busy"] for s in runs()), 15,
                 f"{expect_runs} aster runs")
        return [x for x in api.get("/api/asters") if x["id"] == a["id"]][0]

    time.sleep(1.1)   # run times are whole seconds
    x = run_now(0)
    check("first check" in x["last_note"], f"the first 'changes' check only records the output: {x['last_note']}")
    time.sleep(1.1)
    x = run_now(0)
    open(flag, "w").write("two\n")
    time.sleep(1.1)
    x = run_now(1)
    s = api.session(runs()[0]["id"])
    check("two" in s["messages"][0]["content"], "the check output goes to the model")
    check(s["session"]["title"].startswith("⁂ Watch"), "the run's title")
    wait_for(lambda: any("⁂ ping from aster" in t for t in Telegram.texts()), 10, "notify reaches the phone")

    b = api.post("/api/asters", {"name": "Guard", "project": project["id"], "schedule": "every 6h", "check": "exit 1",
                                 "when": "succeeds", "prompt": "never"})
    api.post(f"/api/asters/{b['id']}/run")
    wait_for(lambda: [x for x in api.get("/api/asters") if x["id"] == b["id"]][0]["last_run"] > 0, 10, "the guard run")
    check(not [s for s in api.get("/api/sessions") if s.get("aster") == b["id"]], "a failing check does not wake 'succeeds'")
    api.post(f"/api/asters/{b['id']}", {"enabled": False})
    check(not [x for x in api.get("/api/asters") if x["id"] == b["id"]][0]["enabled"], "disabled")
    path = os.path.join(DATA, "asters", b["id"] + ".json")   # its run time passes while it is off
    saved = json.load(open(path))
    saved["next_run"] = int(time.time()) - 3600
    json.dump(saved, open(path, "w"))
    last = saved["last_run"]
    guard = api.post(f"/api/asters/{b['id']}", {"enabled": True})
    check(guard["next_run"] >= time.time() + 6 * 3600 - 5, "turned back on, the next run counts from now")
    time.sleep(1.5)
    check([x for x in api.get("/api/asters") if x["id"] == b["id"]][0]["last_run"] == last, "and it does not run at once")
    api.req("DELETE", f"/api/asters/{b['id']}")
    check(len(api.get("/api/asters")) == 1, "deleted")


def test_delete(api, project, folder):
    print("delete")
    api.req("DELETE", "/api/projects/chat", expect=400)
    api.req("DELETE", f"/api/projects/{project['id']}")
    check(not [p for p in api.get("/api/state")["projects"] if p["id"] == project["id"]], "project gone")
    check(not api.get(f"/api/sessions?project={project['id']}"), "its sessions are gone")
    check(api.get("/api/asters") == [], "its asters are gone")
    check(os.path.isfile(os.path.join(folder, "hello.txt")), "its folder stays")


def main():
    global DATA
    tmp = tempfile.mkdtemp(prefix="asterism-e2e-")
    DATA = os.path.join(tmp, "data")
    os.makedirs(DATA)
    mport, tport, port = free_port(), free_port(), free_port()
    json.dump({"telegram_api": f"http://127.0.0.1:{tport}"}, open(os.path.join(DATA, "settings.json"), "w"))
    servers = [ThreadingHTTPServer(("127.0.0.1", mport), ModelHandler), ThreadingHTTPServer(("127.0.0.1", tport), TelegramHandler)]
    for s in servers:
        s.daemon_threads = True
        threading.Thread(target=s.serve_forever, daemon=True).start()
    log = open(os.path.join(tmp, "serve.log"), "w")
    proc = subprocess.Popen([BIN, "serve", "--model-url", f"http://127.0.0.1:{mport}/v1", "--data", DATA,
                             "--port", str(port)], stdout=log, stderr=subprocess.STDOUT)
    api = Api(port)
    try:
        wait_for(lambda: socket.socket().connect_ex(("127.0.0.1", port)) == 0, 10, "the server")
        test_security(api)
        project, sid = test_project_and_tools(api, tmp)
        test_approvals(api, sid)
        test_stop(api, sid)
        test_plan(api, sid)
        test_steer(api, sid)
        test_files(api, sid)
        test_cli(api, os.path.join(tmp, "proj"), port)
        test_telegram(api)
        test_asters(api, project)
        test_delete(api, project, os.path.join(tmp, "proj"))
        openings = {json.dumps(r["messages"][0]) + json.dumps(r["tools"]) for r in Model.requests}
        check(len(openings) == 1, f"every session starts the same way, for reuse ({len(openings)} openings)")
    finally:
        proc.send_signal(signal.SIGTERM)
        try:
            proc.wait(15)
        except subprocess.TimeoutExpired:
            check(False, "the server did not stop within 15 s")
            proc.kill()
        for s in servers:
            s.shutdown()
        log.close()
        if failures:
            print(f"server log: {os.path.join(tmp, 'serve.log')}")
        else:
            shutil.rmtree(tmp, ignore_errors=True)
    print(f"{checks} checks, {failures} failed")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
