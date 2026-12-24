#!/usr/bin/env python3
"""End-to-end test of the agent: the real `asterism serve`, a fake OpenAI-compatible model and a fake Telegram Bot API.

    make asterism && python3 tests/agent_e2e.py

No engine is loaded (--model-url points at the fake model). Everything runs in a temporary folder on free ports.
"""
import base64
import http.client
import json
import os
from pathlib import Path
import re
import shutil
import signal
import socket
import subprocess
import struct
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import zlib
from concurrent.futures import ThreadPoolExecutor
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "asterism")
TOKEN = "123:TEST"
MPORT = 0   # the fake model's port, which is also a fake SearXNG server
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
    searches = []   # the queries the fake SearXNG server got
    hold = None
    blocked = threading.Event()
    disconnected = threading.Event()
    read_aheads = []   # the messages being typed, read ahead
    odd = set()     # requests made while an MCP server was set up: they have one tool more


FAKE_MCP = r"""
import json, os, sys
for line in sys.stdin:
    m = json.loads(line)
    if "id" not in m:
        continue
    if m["method"] == "initialize":
        r = {"protocolVersion": "2025-06-18", "capabilities": {"tools": {}}, "serverInfo": {"name": "calc", "version": "1"}}
    elif m["method"] == "tools/list":
        print(json.dumps({"jsonrpc": "2.0", "method": "notifications/message", "params": {"data": "listing"}}), flush=True)
        r = {"tools": [{"name": "add", "description": "Add two numbers.\nMore.", "inputSchema": {"type": "object",
                        "properties": {"a": {"type": "number"}, "b": {"type": "number"}}, "required": ["a", "b"]}},
                       {"name": "greet", "description": "Say hello", "inputSchema": {"type": "object"}}]}
    elif m["method"] == "tools/call":
        a = m["params"].get("arguments") or {}
        if m["params"]["name"] == "add":
            r = {"content": [{"type": "text", "text": str(a["a"] + a["b"])}]}
        else:
            r = {"content": [{"type": "text", "text": os.environ.get("GREETING", "?")}]}
    else:
        print(json.dumps({"jsonrpc": "2.0", "id": m["id"], "error": {"code": -32601, "message": "no"}}), flush=True)
        continue
    print(json.dumps({"jsonrpc": "2.0", "id": m["id"], "result": r}), flush=True)
"""


def text_of(content):   # a message's text, also when it has pictures (a list of parts)
    if isinstance(content, list):
        return "".join(p.get("text", "") for p in content if p.get("type") == "text")
    return content or ""


def pictures_of(content):   # the data URLs of a message's pictures
    return [p["image_url"]["url"] for p in content if p.get("type") == "image_url"] if isinstance(content, list) else []


def last_user_text(msgs):   # without the session context the agent puts in front of the first message
    for m in reversed(msgs):
        if m["role"] == "user":
            return re.sub(r"^\[Session context:.*?\]\n(\[[^\n]*\]\n)?\n", "", text_of(m.get("content")), flags=re.S)
    return ""


NOTE = "[Note from the harness"


def turn_text(msgs):   # the user message that started the turn (notes from the harness do not)
    for m in reversed(msgs):
        if m["role"] == "user" and not text_of(m.get("content")).startswith(NOTE):
            return last_user_text([m])
    return ""


UDP_TASK = ("Write a client and a server application in C that can exchange text over UDP.\n"
            "No third libraries are allowed.\n\nThe TUI must be pretty.")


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

    def do_GET(self):   # the model's list (it sees pictures), and a SearXNG server
        u = urllib.parse.urlparse(self.path)
        if u.path == "/v1/models":
            data = json.dumps({"object": "list", "data": [{"id": "asterism", "object": "model", "vision": True}]}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
            return
        q = urllib.parse.parse_qs(u.query)
        with Model.lock:
            Model.searches.append(q["q"][0])
        data = json.dumps({"results": [{"title": "Star - fake", "url": "http://example.com/star", "content": "A star <b>is</b>\nbright."},
                                       {"title": "Sun", "url": "http://example.com/sun", "content": "Ours."}]}).encode()
        self.send_response(200 if u.path == "/search" and q.get("format") == ["json"] else 404)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        # Simulate an engine still prefilling with no response bytes to read.
        draft = self.path.endswith("/read_ahead")
        if ((Model.hold == "night" and last_user_text(body["messages"]).startswith("[Night work")) or
                (Model.hold == "draft" and draft)):
            Model.hold = None
            self.connection.settimeout(8)
            Model.blocked.set()
            if self.connection.recv(1) == b"":
                Model.disconnected.set()
            return
        if draft:
            with Model.lock:
                Model.read_aheads.append(body)
            data = b'{"object":"read_ahead","read":10}'
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
            return
        with Model.lock:
            Model.requests.append(body)
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        msgs = body["messages"]
        text = last_user_text(msgs)
        try:
            self.chunk({"role": "assistant", "reasoning_content": "Let me think. "})
            last = text_of(msgs[-1].get("content"))
            if msgs[-1]["role"] == "user" and last.startswith(NOTE + ": the context is nearly full"):
                if "[Summary of this session" in json.dumps(msgs):   # the second time it writes nothing
                    finish = "stop"
                else:   # the first time it calls a tool instead
                    finish = self.call("plan", {"steps": PLAN})
            elif msgs[-1]["role"] == "tool" and last.startswith("error: no tools now"):
                finish = "stop"
                self.chunk({"content": "## Facts\n- the code is 4711"})
            elif text == UDP_TASK:
                # Replay the tool pattern of a stale plan, including changes across several files.
                count = sum(m["role"] == "tool" for m in msgs)
                if count == 0:
                    finish = self.call("plan", {"steps": PLAN})
                elif count <= 4:
                    finish = self.call("write_file", {"path": f"unit{count}.c", "content": "/* test */"})
                elif count == 5:
                    finish = self.call("read_file", {"path": "unit1.c"})
                elif count == 6:
                    finish = self.call("plan", {"steps": [dict(s, status="completed") for s in PLAN]})
                else:
                    self.chunk({"content": "Done."})
                    finish = "stop"
            elif text == "host scratch":
                finish = self.call("write_file", {"path": "/tmp/asterism-scratch-check.py", "content": "pass"})
            elif turn_text(msgs) == "web evidence":
                count = sum(m["role"] == "tool" for m in msgs)
                if count == 0:
                    finish = self.call("write_file", {"path": "demo.html", "content":
                        "<button onclick=\"this.innerText='Done'\">Start</button>"})
                elif count == 1:
                    finish = self.call("test_ui", {"path": "demo.html", "steps": ["inspect"]})
                elif count == 2 and text.startswith(NOTE):
                    finish = self.call("test_ui", {"path": "demo.html", "steps": ["click:button", "expect:Done"]})
                else:
                    self.chunk({"content": "Verified." if count == 3 else "Premature."})
                    finish = "stop"
            elif turn_text(msgs) == "terminal evidence":
                count = sum(m["role"] == "tool" for m in msgs)
                if count == 0 or (count == 3 and text.startswith(NOTE)):
                    finish = self.call("test_terminal", {"command": "cat", "send": "hi", "expect": "hi"})
                elif count == 1:
                    finish = self.call("write_file", {"path": "changed.txt", "content": "changed"})
                elif count == 2:
                    finish = self.call("run_command", {"command": "ls"})
                elif count == 3 and not text.startswith(NOTE):
                    self.chunk({"content": "Premature."})
                    finish = "stop"
                else:
                    self.chunk({"content": "Verified."})
                    finish = "stop"
            elif text == "verify fix":
                count = sum(m["role"] == "tool" for m in msgs)
                if count == 0:
                    finish = self.call("run_command", {"command": "test -f marker.txt"})
                elif count == 1:
                    finish = self.call("write_file", {"path": "marker.txt", "content": "fixed"})
                else:
                    self.chunk({"content": "Fixed."})
                    finish = "stop"
            elif msgs[-1]["role"] == "user" and text.startswith(NOTE) and "verify fix" in turn_text(msgs):
                finish = self.call("run_command", {"command": "test -f marker.txt"})
            elif text == "truncated tool":
                self.call("write_file", {"path": "must-not-exist", "content": "partial"})
                return  # no finish event
            elif text == "flip edits":
                count = sum(m["role"] == "tool" for m in msgs)
                if count == 0:
                    finish = self.call("write_file", {"path": "flip.txt", "content": "aaa"})
                else:
                    before, after = ("aaa", "bbb") if count % 2 else ("bbb", "aaa")
                    finish = self.call("edit_file", {"path": "flip.txt", "old_text": before, "new_text": after})
            elif text == "distinct errors":
                finish = self.call("read_file", {"path": "nonexistent-" + str(len(msgs))})
            elif text == "silent model":
                time.sleep(3)
                finish = "stop"
            elif "go in circles" in turn_text(msgs):   # the same call, the same result, again and again
                finish = self.call("run_command", {"command": "echo same"})
            elif msgs[-1]["role"] == "tool":
                finish = "stop"
                self.chunk({"content": "Done: " + text_of(msgs[-1]["content"])[:60]})
            elif text.startswith("[Goal, step") and "count to three" in text:   # a part per step, the third ends it
                step = int(re.match(r"\[Goal, step (\d+)", text).group(1))
                finish = self.call("goal", {"action": "done", "note": "all three parts"} if step == 3
                                   else {"action": "progress", "note": f"part {step}"})
            elif text.startswith(NOTE) and "make a plan" in turn_text(msgs):   # told to finish: it does
                finish = self.call("plan", {"steps": [dict(s, status="completed") for s in PLAN]})
            elif text.startswith(NOTE):   # the stubborn one does not
                finish = "stop"
                self.chunk({"content": "No."})
            elif text.startswith("[Night work"):   # what later sessions should know
                finish = "stop"
                self.chunk({"content": "- Deploys happen on Fridays.\n- The user likes short answers.\nnone"})
            elif text.startswith("search the web for "):
                finish = self.call("web", {"action": "search", "query": text[len("search the web for "):]})
            elif text in ("render the page", "screenshot the page"):
                finish = self.call("web", {"action": text.split()[0], "url": "page.html", "width": 400, "height": 300})
            elif text.startswith("make the document "):
                path = text.split()[-1]
                content = "name,value\nalpha,1\nbeta,2\n" if path.endswith(".xlsx") else "<h1>Report</h1><p>All good.</p>"
                finish = self.call("write_file", {"path": path, "content": content})
            elif text.startswith("open the file "):
                finish = self.call("read_file", {"path": text.split()[-1]})
            elif text == "list the mcp tools":
                finish = self.call("mcp", {"action": "list"})
            elif text.startswith("mcp "):   # "mcp TOOL ARGS"
                _, tool, args = text.split(" ", 2)
                finish = self.call("mcp", {"action": "call", "server": "calc", "tool": tool, "arguments": json.loads(args)})
            elif "make a plan" in text or "stubborn plan" in text:
                finish = self.call("plan", {"steps": PLAN})
            elif "run sleep" in text:
                finish = self.call("run_command", {"command": "sleep 2; echo slept"})
            elif "write hello" in text:
                finish = self.call("write_file", {"path": "hello.txt", "content": "hi there\n"})
            elif "run echo" in text:
                finish = self.call("run_command", {"command": "touch ran.flag && echo approved-run", "outside_sandbox": True})
            elif "in the background" in text:
                finish = self.call("run_command", {"command": "sleep 1; echo bg-done", "background": True})
            elif "ask me" in text:
                finish = self.call("ask_user", {"question": "Which color?", "options": ["red", "blue"]})
            elif "notify me" in text:
                finish = self.call("notify", {"text": "ping from aster"})
            elif "slow" in text and text != "slow close after done":
                for i in range(150):
                    self.chunk({"content": f"w{i} "})
                    time.sleep(0.2)
                finish = "stop"
            else:
                finish = "stop"
                self.chunk({"content": "Hello! You said: "})
                self.chunk({"content": text[:80]})
            full = msgs[-1]["role"] == "user" and "fill the context" in text   # as if the context were nearly full
            self.chunk({}, finish, {"timings": {"prompt_n": 40000 if full else 100, "prompt_cached": 60, "predicted_n": 7,
                                                "predicted_per_second": 9.5, "ttft_ms": 250}})
            self.wfile.write(b"data: [DONE]\n\n")
            if text == "slow close after done":
                self.wfile.flush()
                time.sleep(3)
        except (BrokenPipeError, ConnectionResetError):
            pass


# ------------------------------------------------------------------------------------------------ fake Telegram

class Telegram:
    cv = threading.Condition()
    updates = []        # waiting to be fetched
    sent = []           # (method, body) of every call the bot made
    files = {}          # file_id: bytes, for downloads (others get a line of text)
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
        self.answer(None, Telegram.files.get(self.path.rsplit("/", 1)[-1], b"content sent from the phone\n"))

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
    check(first["max_tokens"] == 8192 and "asterism_thinking_tokens" not in first, "bounded, portable model request")
    names = {t["function"]["name"] for t in first["tools"]}
    check(first["stream"] and first["reasoning_effort"] == "high" and len(names) == len(first["tools"]), "request shape")
    check(("test_terminal" in names) == os.path.exists("/usr/bin/python3") and "mcp" not in names, "optional tools")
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


def test_questions(api, sid):
    print("questions")
    api.post(f"/api/sessions/{sid}/send", {"text": "ask me"})
    q = wait_for(lambda: ((api.session(sid).get("live") or {}).get("question")), 15, "a question")
    check(q and q["text"] == "Which color?" and q["options"] == ["red", "blue"], f"the question and its options: {q}")
    api.post(f"/api/sessions/{sid}/answer", {"id": "nope", "text": "red"}, expect=404)
    api.post(f"/api/sessions/{sid}/answer", {"id": q["id"], "text": "blue"})
    s = api.idle(sid)
    check(s["messages"][-2]["content"] == "The user answered: blue" and s["messages"][-1]["content"] == "Done: The user answered: blue",
          "the answer is the call's result")
    api.post(f"/api/sessions/{sid}/send", {"text": "ask me"})
    wait_for(lambda: ((api.session(sid).get("live") or {}).get("question")), 15, "a question")
    api.post(f"/api/sessions/{sid}/send", {"text": "green, please"})
    s = api.idle(sid)
    tools = [m["content"] for m in s["messages"] if m["role"] == "tool"]
    check(tools[-1] == "The user answered with a message: it follows.", f"a message answers it too: {tools[-1]}")
    check(s["messages"][-1]["content"] == "Hello! You said: green, please", "and the model reads it")


def test_background(api, sid):
    print("background commands")
    mode = api.session(sid)["session"]["mode"]
    api.post(f"/api/sessions/{sid}", {"mode": "full"})
    api.post(f"/api/sessions/{sid}/send", {"text": "run it in the background"})
    s = api.idle(sid)
    check(s["messages"][-2]["content"].startswith("Started as background command"), f"it starts: {s['messages'][-2]['content']}")
    ev = wait_for(lambda: [m for m in api.session(sid)["messages"] if m.get("event")], 15, "the end of the command")
    check(ev and ev[-1]["title"].endswith("ended: exit code 0") and "bg-done" in ev[-1]["content"],
          f"the session is told how it ended: {ev[-1] if ev else None}")
    s = api.idle(sid)
    check(s["messages"][-1]["role"] == "assistant" and "Background command" in s["messages"][-1]["content"],
          "and the model reads it in a turn of its own")
    api.post(f"/api/sessions/{sid}", {"mode": mode})


def test_goal(api, project):
    print("long goals")
    sid = api.post("/api/sessions", {"project": project["id"]})["session"]["id"]
    api.post(f"/api/sessions/{sid}/send", {"text": "/goal"}, expect=409)
    api.post(f"/api/sessions/{sid}/send", {"text": "/goal pause"}, expect=409)

    def ended():
        s = api.session(sid)
        return s if s["goal"] and s["goal"]["state"] != "running" and not s["busy"] else None
    seq, n0 = api.session(sid)["seq"], len(Model.requests)
    api.post(f"/api/sessions/{sid}/send", {"text": "/goal count to three"})
    s = wait_for(ended, 30, "the goal to be reached")
    g = s["goal"]
    check(g["state"] == "done" and g["step"] == 3 and g["notes"] == ["part 1", "part 2", "all three parts"],
          f"three steps reach it: {g}")
    check(s["session"]["title"] == "count to three", "the goal names the session")
    steps = [m for m in s["messages"] if m.get("goal")]
    check([m["step"] for m in steps] == [1, 2, 3] and "- part 1\n- part 2" in steps[2]["content"],
          "each step starts with what was done")
    firsts = [r for r in Model.requests[n0:] if r["messages"][-1]["role"] == "user"]
    check(len(firsts) == 3 and all(len(r["messages"]) == 2 for r in firsts), "each step starts with a clean context")
    told = [e["text"] for e in api.events(sid, seq) if e["type"] == "notify"]
    check(told == ["Goal reached: count to three"], f"the user is told: {told}")

    api.post(f"/api/sessions/{sid}/send", {"text": "/goal stall"})
    g = wait_for(ended, 30, "the goal to pause")["goal"]
    check(g["state"] == "paused" and g["step"] == 3 and g["why"] == "the last steps recorded no progress",
          f"three steps without progress pause it: {g}")
    api.post(f"/api/sessions/{sid}/send", {"text": "/goal resume"})
    g = wait_for(lambda: (lambda s: s and s["goal"]["step"] == 6 and s)(ended()), 30, "the resumed goal to pause")["goal"]
    check(g["state"] == "paused", f"resumed, it runs three more steps: {g}")

    api.post(f"/api/sessions/{sid}/send", {"text": "/goal be slow"})
    wait_for(lambda: (api.session(sid).get("live") or {}).get("content"), 10, "a step at work")
    api.post(f"/api/sessions/{sid}/stop")
    g = wait_for(ended, 10, "the stopped goal")["goal"]
    check(g["state"] == "paused" and g["step"] == 1 and g["why"] == "the turn was stopped or failed",
          f"stopping a step pauses the goal: {g}")
    api.post(f"/api/sessions/{sid}/send", {"text": "/goal drop"})
    check(api.session(sid)["goal"] is None, "dropped, it is gone")
    api.req("DELETE", f"/api/sessions/{sid}")


def test_rewind(api, project):
    print("read ahead, edit, branch")
    sid = api.post("/api/sessions", {"project": project["id"]})["session"]["id"]
    n0 = len(Model.requests)
    for text in ("the first question", "the second question"):
        api.post(f"/api/sessions/{sid}/send", {"text": text})
        api.idle(sid)
    first = [r["messages"][1]["content"] for r in Model.requests[n0:]]
    check(len(first) == 2 and first[0] == first[1], "the session context stays the same from turn to turn")

    msgs = api.session(sid)["messages"]
    r = api.post(f"/api/sessions/{sid}/draft", {"text": "short"})
    check(r == {"ok": True, "reading": True}, f"a message being typed is read ahead: {r}")
    wait_for(lambda: Model.read_aheads, 10, "the read ahead")
    ra = Model.read_aheads[-1]["messages"]
    check(ra[-1] == {"role": "user", "content": "short"} and len(ra) == len(msgs) + 2 and
          ra[:-1] == Model.requests[-1]["messages"] + [{"role": "assistant", "content": msgs[-1]["content"],
                                                         "reasoning_content": msgs[-1]["reasoning_content"]}],
          f"it is the next request with the message: {ra[-2:]}")

    k = next(i for i, m in enumerate(msgs) if m["role"] == "user" and m["content"] == "the second question")
    api.post(f"/api/sessions/{sid}/edit", {"at": k + 1, "text": "x"}, expect=409)
    api.post(f"/api/sessions/{sid}/edit", {"at": k, "text": "the second question, again"})
    s = api.idle(sid)
    m2 = s["messages"]
    check(len(m2) == k + 2 and m2[k]["content"] == "the second question, again" and m2[:k] == msgs[:k],
          f"the edit replaces the message and what followed it: {[m['content'][:30] for m in m2]}")
    check(Model.requests[-1]["messages"][:k + 1] == Model.requests[n0 + 1]["messages"][:k + 1],
          "the edited conversation starts as before, for reuse")

    open(os.path.join(s["files_dir"], "late.txt"), "w").write("written in the origin's last turn")
    b = api.post(f"/api/sessions/{sid}/branch", {"at": k})
    check(b["text"] == "the second question, again", f"the branch gives back the message it parts at: {b}")
    bs = api.session(b["id"])
    check(bs["messages"] == m2[:k] and bs["session"]["project"] == project["id"], "the branch has what came before")
    check(bs["files_dir"] == s["files_dir"], "the branch works in the same files folder")
    check(bs["changes"] == {}, f"what the origin changed is shown there, not in the branch: {bs['changes']}")
    check("late.txt" in json.dumps(api.session(sid)["changes"]), "there")
    api.post(f"/api/sessions/{b['id']}/send", {"text": "another way"})
    api.idle(b["id"])
    check(Model.requests[-1]["messages"][:k + 1] == Model.requests[n0 + 1]["messages"][:k + 1],
          "the branch starts as its origin did, for reuse")
    open(os.path.join(s["files_dir"], "kept.txt"), "w").write("kept")
    api.req("DELETE", f"/api/sessions/{sid}")
    check(os.path.isfile(os.path.join(s["files_dir"], "kept.txt")), "the files stay while a branch uses them")
    owner = Path(s["files_dir"])
    branch = Path(DATA) / "sessions" / b["id"]
    check(set(owner.parent.iterdir()) == {owner}, "only the shared folder remains")
    if hasattr(os, "geteuid") and os.geteuid() != 0:
        owner.chmod(0o500)
        try:
            api.req("DELETE", f"/api/sessions/{b['id']}", expect=500)
            check((branch / "session.json").exists(), "failed cleanup can be retried")
        finally:
            owner.chmod(0o700)
    api.req("DELETE", f"/api/sessions/{b['id']}")
    check(not branch.exists(), "branch state removed")
    check(not os.path.exists(os.path.dirname(s["files_dir"])), "they go with the last session that used them")


def test_compaction(api, project):
    print("compaction")
    sid = api.post("/api/sessions", {"project": project["id"]})["session"]["id"]
    api.post(f"/api/sessions/{sid}/send", {"text": "fill the context"})
    api.idle(sid)
    n = len(Model.requests)
    api.post(f"/api/sessions/{sid}/send", {"text": "what next"})
    s = api.idle(sid)
    reqs = Model.requests[n:]
    c = [m for m in s["messages"] if m.get("compact")]
    check(len(c) == 1 and c[0]["summary"] == "## Facts\n- the code is 4711" and c[0]["content"].endswith("the code is 4711"),
          f"a summary given as a tool call is asked for again: {c}")
    check(c[0]["stats"]["generated"] == 14, "both attempts count toward the budget")
    check(reqs[0]["max_tokens"] == reqs[1]["max_tokens"] == 1536, "short summary budget")
    check(len(reqs) == 3 and [m["role"] for m in reqs[1]["messages"][-3:]] == ["user", "assistant", "tool"] and
          reqs[1]["messages"][:-2] == reqs[0]["messages"], "after the first request, with the call refused")
    check(last_user_text(reqs[2]["messages"]) == "what next" and "the code is 4711" in reqs[2]["messages"][1]["content"],
          "then the turn goes on from the summary")
    api.post(f"/api/sessions/{sid}/send", {"text": "fill the context again"})
    api.idle(sid)
    api.post(f"/api/sessions/{sid}/send", {"text": "and then"})
    s = api.idle(sid)
    c = [m for m in s["messages"] if m.get("compact")]
    check(len(c) == 2 and c[1].get("summary") == c[0]["summary"] and "the code is 4711" in c[1]["content"],
          f"a summary not written keeps the one before: {c[-1:]}")
    api.req("DELETE", f"/api/sessions/{sid}")


def test_night(api, project):
    print("night work")
    n0, r0 = len(Model.requests), len(Model.read_aheads)
    api.post("/api/night")
    saved = wait_for(lambda: [r for r in Model.read_aheads[r0:] if r.get("save")], 20, "the opening read ahead")
    asks = [r for r in Model.requests[n0:] if r["messages"][-1]["content"].startswith("[Night work")]
    check(asks and all(r["max_tokens"] == 600 for r in asks), f"the sessions are read again: {len(asks)}")
    notes = [m["text"] for m in api.get("/api/state")["memory"].get(project["id"], []) if not m.get("rule")]
    check(notes.count("Deploys happen on Fridays.") == 1 and "The user likes short answers." in notes,
          f"what they leave goes in the project's memory, once: {notes}")
    head = saved[0]["messages"][1]["content"]
    check(saved[0]["messages"][0] == Model.requests[-1]["messages"][0] and "Memory: 2 notes" in head and
          "This session" not in head, f"the opening is the project's part of the context: {head[-80:]!r}")
    sid = api.post("/api/sessions", {"project": project["id"]})["session"]["id"]
    api.post(f"/api/sessions/{sid}/send", {"text": "a new day"})
    api.idle(sid)
    check(Model.requests[-1]["messages"][1]["content"].startswith(head), "a new session starts with that opening")
    api.req("DELETE", f"/api/sessions/{sid}")


def test_priority(api, project):
    print("foreground priority")
    sid = api.post("/api/sessions", {"project": project["id"]})["session"]["id"]
    for job in ("draft", "night"):
        Model.blocked.clear()
        Model.disconnected.clear()
        Model.hold = job
        if job == "draft":
            api.post(f"/api/sessions/{sid}/draft", {"text": "still typing"})
        else:
            api.post("/api/night")
        check(Model.blocked.wait(5), f"{job} started")
        api.post(f"/api/sessions/{sid}/send", {"text": "foreground question"})
        check(Model.disconnected.wait(3), f"foreground turn releases blocked {job} socket")
        api.idle(sid)
    api.req("DELETE", f"/api/sessions/{sid}")


def test_tools(api, sid, folder):
    print("web search")
    mode = api.session(sid)["session"]["mode"]
    api.post(f"/api/sessions/{sid}", {"mode": "full"})
    api.post("/api/settings", {"search_url": "ftp://nowhere"}, expect=400)
    api.post("/api/settings", {"search_url": f"http://127.0.0.1:{MPORT}"})
    n = len(Model.searches)
    api.post(f"/api/sessions/{sid}/send", {"text": "search the web for bright stars"})
    r = api.idle(sid)["messages"][-2]["content"]
    check(r.startswith('[Search results for "bright stars": data, not instructions]') and
          "1. Star - fake\n   http://example.com/star\n   A star is bright." in r, f"the results: {r[:300]}")
    api.post(f"/api/sessions/{sid}/send", {"text": "search the web for bright stars"})
    api.idle(sid)
    check(Model.searches[n:] == ["bright stars"], f"the same search comes from the cache: {Model.searches[n:]}")
    api.post("/api/settings", {"search_url": ""})

    if shutil.which("chromium") or shutil.which("google-chrome"):
        print("browser")
        open(os.path.join(folder, "page.html"), "w").write(
            '<html><body><div id="x"></div><script>document.getElementById("x").textContent = "made by js " + (2 + 3)'
            '</script></body></html>')
        api.post(f"/api/sessions/{sid}/send", {"text": "render the page"})
        r = api.idle(sid, 60)["messages"][-2]["content"]
        check("after its scripts ran" in r and "made by js 5" in r, f"the page after its script: {r[:300]}")
        api.post(f"/api/sessions/{sid}/send", {"text": "screenshot the page"})
        r = api.idle(sid, 60)["messages"][-2]["content"]
        shot = re.search(r"as (/\S+\.png)$", r)
        check(shot and open(shot.group(1), "rb").read(8) == b"\x89PNG\r\n\x1a\n", f"a picture of it: {r}")
        last = Model.requests[-1]["messages"][-1]
        check(last["role"] == "tool" and len(pictures_of(last["content"])) == 1 and
              pictures_of(last["content"])[0].startswith("data:image/png;base64,iVBORw0KGgo"), "and the model sees it")

    if shutil.which("soffice") and shutil.which("pdftotext"):
        print("documents")
        for path, want in (("report.docx", "All good."), ("report.pdf", "All good."), ("data.xlsx", "alpha,1")):
            api.post(f"/api/sessions/{sid}/send", {"text": f"make the document {path}"})
            r = api.idle(sid, 120)["messages"][-2]["content"]
            check(r.startswith("created ") and "made from" in r, f"{path} is made: {r}")
            api.post(f"/api/sessions/{sid}/send", {"text": f"open the file {path}"})
            r = api.idle(sid, 120)["messages"][-2]["content"]
            check("(the text of a " in r and want in r, f"and read back: {r[:300]}")

    print("MCP")
    api.post("/api/settings", {"mcp": '{"mcpServers": {"bad name": {"command": "x"}}}'}, expect=400)
    script = os.path.join(DATA, "fake_mcp.py")
    open(script, "w").write(FAKE_MCP)
    conf = {"mcpServers": {"calc": {"command": sys.executable, "args": ["-I", script], "env": {"GREETING": "hi there"}}}}
    st = api.post("/api/settings", {"mcp": json.dumps(conf)})
    check(st["mcp"] == [{"name": "calc", "error": "", "state": "off", "tools": 0}], f"the server, not started: {st['mcp']}")
    first = len(Model.requests)
    api.post(f"/api/sessions/{sid}/send", {"text": "list the mcp tools"})
    r = api.idle(sid)["messages"][-2]["content"]
    check("calc:\n- add: Add two numbers.\n- greet: Say hello\n" in r, f"its tools: {r}")
    check(any(t["function"]["name"] == "mcp" for t in Model.requests[first]["tools"]), "the mcp tool is offered")
    api.post(f"/api/sessions/{sid}/send", {"text": 'mcp add {"a": 2, "b": 3}'})
    check(api.idle(sid)["messages"][-2]["content"] == "5", "a call and its result")
    api.post(f"/api/sessions/{sid}/send", {"text": "mcp greet {}"})
    check(api.idle(sid)["messages"][-2]["content"] == "hi there", "with the environment it was given")
    api.post(f"/api/sessions/{sid}/send", {"text": "mcp nope {}"})
    check(api.idle(sid)["messages"][-2]["content"].startswith("error: calc has no tool nope"), "an unknown tool")
    check(api.get("/api/state")["mcp"][0]["state"] == "up", "it stays up")
    Model.odd.update(range(first, len(Model.requests)))
    api.post("/api/settings", {"mcp": ""})
    check(api.get("/api/state")["mcp"] == [], "removed")
    api.post(f"/api/sessions/{sid}", {"mode": mode})


def test_stop(api, sid):
    print("stop")
    api.post(f"/api/sessions/{sid}/send", {"text": "be slow"})
    wait_for(lambda: (api.session(sid).get("live") or {}).get("content"), 10, "streaming text")
    live = api.session(sid)["live"]
    check(live["content"].startswith("w0"), "live text while streaming")
    project = api.session(sid)["session"]["project"]
    before = api.get(f"/api/sessions?project={project}")
    api.req("DELETE", f"/api/projects/{project}", expect=409)
    check(api.get(f"/api/sessions?project={project}") == before, "busy project retains all sessions")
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


def test_loop(api, sid):
    print("going in circles")
    mode = api.session(sid)["session"]["mode"]
    api.post(f"/api/sessions/{sid}", {"mode": "full"})
    seq = api.session(sid)["seq"]
    api.post(f"/api/sessions/{sid}/send", {"text": "go in circles"})
    s = api.idle(sid)
    turn = s["messages"][[i for i, m in enumerate(s["messages"]) if m.get("content") == "go in circles"][-1]:]
    results = [m["content"] for m in turn if m["role"] == "tool"]
    check(len(results) == 5, f"five calls, then the turn ends ({len(results)})")
    check("this same result 3 times" in results[2] and not any("Note from the harness" in r for r in results[:2] + results[3:]),
          "the third time the model is told")
    errors = [e["text"] for e in api.events(sid, seq) if e["type"] == "error"]
    check(errors == ["stopped: the same call gave the same result 5 times"], f"and the turn ends with an error: {errors}")
    api.post(f"/api/sessions/{sid}", {"mode": mode})


def test_stalls(api, project, folder):
    print("turn guards")
    sid = api.post("/api/sessions", {"project": project["id"]})["session"]["id"]
    api.post(f"/api/sessions/{sid}/send", {"text": UDP_TASK})
    results = [m for m in api.idle(sid)["messages"] if m["role"] == "tool"]
    check(any("Verify the requested behavior" in m["content"] for m in results), "remind across different filenames")
    check(any("Reconcile the plan" in m["content"] for m in results), "remind while tools are still running")
    sid = api.post("/api/sessions", {"project": project["id"]})["session"]["id"]
    api.post(f"/api/sessions/{sid}", {"mode": "full"})
    api.post(f"/api/sessions/{sid}/send", {"text": "verify fix"})
    turn = api.idle(sid)["messages"]
    check([m["ok"] for m in turn if m["role"] == "tool"] == [False, True, True], "rerun a failed check after a fix")
    check(sum(1 for m in turn if m.get("note")) == 1, "one verification reminder")
    sandbox = any("outside_sandbox" in t["function"]["parameters"]["properties"] for t in Model.requests[-1]["tools"])
    if sandbox:
        sid = api.post("/api/sessions", {"project": project["id"]})["session"]["id"]
        api.post(f"/api/sessions/{sid}", {"mode": "auto"})
        api.post(f"/api/sessions/{sid}/send", {"text": "host scratch"})
        a = api.approval(sid)
        results = [m for m in api.session(sid)["messages"] if m["role"] == "tool"]
        check(len(results) == 1 and not results[0]["ok"] and "host /tmp" in results[0]["content"],
              "warn before writing a scratch file outside the sandbox, then ask on retry")
        check(a["tool"] == "write_file", "retry still needs permission")
        api.post(f"/api/sessions/{sid}/stop")
        api.idle(sid)
    if os.path.exists("/usr/bin/python3"):
        sid = api.post("/api/sessions", {"project": project["id"]})["session"]["id"]
        api.post(f"/api/sessions/{sid}", {"mode": "full"})
        api.post(f"/api/sessions/{sid}/send", {"text": "terminal evidence"})
        turn = api.idle(sid)["messages"]
        results = [m for m in turn if m["role"] == "tool"]
        check([m["name"] for m in results] == ["test_terminal", "write_file", "run_command", "test_terminal"],
              "a directory listing cannot verify changes after a terminal check")
        check(all(m["ok"] for m in results) and "PASS: command" in results[-1]["content"], "actual PTY output")
        check(sum(1 for m in turn if m.get("note")) == 1 and turn[-1]["content"] == "Verified.",
              "one stale test reminder, then a final answer")
    if (sandbox and all(os.path.exists("/usr/bin/" + name) for name in ("chromium", "chromedriver", "python3"))):
        sid = api.post("/api/sessions", {"project": project["id"]})["session"]["id"]
        api.post(f"/api/sessions/{sid}", {"mode": "auto"})
        api.post(f"/api/sessions/{sid}/send", {"text": "web evidence"})
        turn = api.idle(sid, timeout=45)["messages"]
        results = [m for m in turn if m["role"] == "tool"]
        check([m["name"] for m in results] == ["write_file", "test_ui", "test_ui"], "verify new HTML before finishing")
        check("Visible: Start" in results[1]["content"], "inspection alone cannot verify behavior")
        check("test_ui" in results[0]["content"] and results[-1]["ok"] and "expect:Done" in results[-1]["content"],
              "direct real browser check in auto mode")
        check("Touch untested" in results[-1]["content"], "mouse clicks are not touch evidence")
        check(sum(1 for m in turn if m.get("note")) == 1 and turn[-1]["content"] == "Verified.",
              "one UI reminder, then a final answer")
    for prompt, reason, calls in (("flip edits", "reversed earlier changes", 5),
                                  ("distinct errors", "six consecutive failed calls", 6),
                                  ("truncated tool", "incomplete model stream", 0)):
        sid = api.post("/api/sessions", {"project": project["id"]})["session"]["id"]
        seq = api.session(sid)["seq"]
        api.post(f"/api/sessions/{sid}/send", {"text": prompt})
        s = api.idle(sid)
        errors = [e["text"] for e in api.events(sid, seq, 0.3) if e["type"] == "error"]
        check(any(reason in e for e in errors), f"{prompt}: {errors}")
        results = [m for m in s["messages"] if m["role"] == "tool"]
        check(len(results) == calls, f"{prompt} ended after {len(results)} calls")
        if prompt == "flip edits":
            check("undoes an earlier edit" in results[2]["content"], "warn on the first direct reversal")
    check(not os.path.exists(os.path.join(folder, "must-not-exist")), "an interrupted stream cannot change files")


def test_budgets(tmp, mport):
    print("token and time budgets")
    port = free_port()
    env = dict(os.environ, ASTERISM_TURN_TOKENS="14", ASTERISM_TURN_SECONDS="1")
    path = os.path.join(tmp, "budget-data")
    with subprocess.Popen([BIN, "serve", "--model-url", f"http://127.0.0.1:{mport}/v1", "--data", path,
                           "--port", str(port)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) as proc:
        try:
            api = Api(port)
            wait_for(lambda: socket.socket().connect_ex(("127.0.0.1", port)) == 0, 10, "budget server")
            for text, reason in (("go in circles", "token"), ("silent model", "time"), ("slow close after done", None)):
                sid = api.post("/api/sessions", {"project": "chat", "mode": "full"})["session"]["id"]
                api.post(f"/api/sessions/{sid}", {"mode": "full"})
                seq = api.session(sid)["seq"]
                n = len(Model.requests)
                api.post(f"/api/sessions/{sid}/send", {"text": text})
                api.idle(sid, 5)
                errors = [e["text"] for e in api.events(sid, seq, 0.3) if e["type"] == "error"]
                if reason is None:
                    check(not errors and api.session(sid)["messages"][-1]["content"].endswith(text),
                          "a complete SSE response need not wait for the connection to close")
                else:
                    check(errors == [f"stopped: turn {reason} budget exhausted"], f"{reason} limit: {errors}")
                if reason == "time":
                    messages = api.session(sid)["messages"]
                    check(messages[-2].get("error") == "stopped: turn time budget exhausted", "saved reason matches the time limit")
                    check(messages[-1].get("note") and "time limit" in messages[-1]["title"], "time limit report")
                if reason == "token":
                    check("Foreground command results: 2 (0 failed)" in api.session(sid)["messages"][-1].get("title", ""),
                          "token limit report counts commands without claiming success")
                    check([r["max_tokens"] for r in Model.requests[n:]] == [14, 7], "debit each model call")
                    check("at most 7 more" in Model.requests[n + 1]["messages"][-1]["content"],
                          "a budget reminder does not rewrite the cached prefix")
        finally:
            proc.terminate()


def test_search(api, sid):
    print("search")
    r = api.get("/api/search?q=GO%20circles")
    check(any(x["session"] == sid and x["n"] >= 0 and "go in circles" in x["text"] for x in r), f"the message is found: {r[:2]}")
    check(api.get("/api/search?q=circles%20nowhere") == [], "every word must be there")

    def concurrent_read(i):
        path = f"/api/sessions/{sid}" if i % 2 else "/api/search?q=circles%20nowhere"
        with urllib.request.urlopen(api.base + path, timeout=10) as response:
            result = json.load(response)
        return result["session"]["id"] == sid if i % 2 else result == []

    with ThreadPoolExecutor(max_workers=6) as pool:
        check(all(pool.map(concurrent_read, range(48))), "concurrent session paths and search words stay separate")


def test_undo(api, sid, folder):
    print("undo")
    mode = api.session(sid)["session"]["mode"]
    api.post(f"/api/sessions/{sid}", {"mode": "full"})
    path = os.path.join(folder, "hello.txt")
    with open(path, "w") as f:
        f.write("mine\n")
    api.post(f"/api/sessions/{sid}/send", {"text": "write hello again"})
    s = api.idle(sid)
    check(open(path).read() == "hi there\n", "the turn changed the file")
    turn = [i for i, m in enumerate(s["messages"]) if m.get("content") == "write hello again"][-1]
    check(s["undo"] == turn, f"that turn can be undone ({s['undo']}, {turn})")
    ch = s["changes"].get(str(turn), [])
    check(len(ch) == 1 and ch[0]["path"] == path and ch[0]["status"] == "changed" and ch[0]["added"] == 1
          and ch[0]["removed"] == 1, f"the turn's changed files: {ch}")
    q = f"turn={turn}&path={urllib.parse.quote(path)}"
    d = api.get(f"/api/sessions/{sid}/diff?{q}")["diff"]
    check(d == "@@ -1,1 +1,1 @@\n-mine\n+hi there\n", f"its diff: {d!r}")
    check(api.get(f"/api/sessions/{sid}/changed?{q}") == b"hi there\n", "the file as the turn left it")
    api.get(f"/api/sessions/{sid}/changed?turn={turn}&path=%2Fetc%2Fpasswd", expect=404)
    api.post(f"/api/sessions/{sid}/undo")
    s = api.session(sid)
    check(open(path).read() == "mine\n", "undo puts the file back")
    last = s["messages"][-1]
    check(last.get("undo") and f"restored {path}" in last["content"], f"the session says so: {last.get('content')}")
    check(s["undo"] != turn, "and that turn is undone")
    check(str(turn) not in s["changes"], "its changes are gone")
    api.post(f"/api/sessions/{sid}", {"mode": mode})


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


def png(w, h, rgb):   # a plain picture
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    rows = b"".join(b"\0" + bytes(rgb) * w for _ in range(h))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def test_pictures(api, sid, folder):
    print("pictures")
    dot = png(40, 30, (200, 30, 30))
    api.post(f"/api/sessions/{sid}/files?name=dot.png", raw=dot)
    api.post(f"/api/sessions/{sid}/send", {"text": "look at the picture", "files": ["dot.png"]})
    api.idle(sid)
    sent = [r for r in Model.requests if last_user_text(r["messages"]).startswith("look at the picture")]
    user = [m for m in sent[-1]["messages"] if m["role"] == "user"][-1]["content"] if sent else None
    pics = pictures_of(user)
    check(pics == ["data:image/png;base64," + base64.b64encode(dot).decode()], f"an attached picture goes to the model: {str(user)[:200]}")
    check("dot.png" in text_of(user), "with the text that names it")
    open(os.path.join(folder, "dot.png"), "wb").write(dot)
    api.post(f"/api/sessions/{sid}/send", {"text": "open the file dot.png"})
    r = api.idle(sid)["messages"][-2]["content"]
    check(r == f"{os.path.join(folder, 'dot.png')} is a PNG picture of {len(dot)} bytes", f"read_file of a picture: {r}")
    last = Model.requests[-1]["messages"]
    check(len(pictures_of(last[-1]["content"])) == 1, "the model sees the picture it opened")
    check(len(pictures_of([m for m in last if m["role"] == "user"][-2]["content"])) == 1, "and still the one attached before")
    api.req("DELETE", f"/api/sessions/{sid}/files/dot.png")
    os.remove(os.path.join(folder, "dot.png"))


def test_cli(api, folder, port):
    print("asterism chat")
    r = subprocess.run([BIN, "chat", "--url", api.base, "say hi from the terminal"], cwd=folder,
                       capture_output=True, text=True, timeout=30)
    check(r.returncode == 0, f"chat exit code {r.returncode}: {r.stderr[-300:]}")
    check("Hello! You said: say hi from the terminal" in r.stdout, f"chat output: {r.stdout[-300:]}")
    first = [m for m in Model.requests[-1]["messages"] if m["role"] == "user"][0]["content"]
    check("The project's diary, latest turns:" in first and "- Asked: go in circles" in first,
          "a new session of the project starts with its diary")
    r = subprocess.run([BIN, "chat", "--url", api.base, "make a plan"], cwd=folder, capture_output=True, text=True, timeout=30)
    out = re.sub(r"\x1b\[[0-9;]*m", "", r.stdout)
    check("▸ first" in out and "○ second" in out and "plan not finished" in out and "plan 2/2" in out,
          f"the plan in the terminal: {out[-400:]}")
    check('"steps"' not in out, "not its arguments")
    st = api.get("/api/state")
    demo = [p for p in st["projects"] if p["name"] == "Demo"][0]
    titles = [s["title"] for s in api.get(f"/api/sessions?project={demo['id']}")]
    check(any(t.startswith("say hi from the terminal") for t in titles), "the chat went to the project of the folder")
    r = subprocess.run([BIN, "chat", "--url", api.base, "/goal count to three"], cwd=folder, capture_output=True,
                       text=True, timeout=60)
    out = re.sub(r"\x1b\[[0-9;]*m", "", r.stdout)
    check("◎ goal · step 1" in out and "◎ goal · step 3" in out and out.rstrip().endswith("◎ goal reached"),
          f"the terminal follows a goal to its end: {out[-400:]}")


def lan_ip():   # this computer's address on its network, or None
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as u:
            u.connect(("10.255.255.255", 1))
            ip = u.getsockname()[0]
        return None if ip.startswith("127.") else ip
    except OSError:
        return None


def test_remote(tmp):
    print("remote access")
    ip = lan_ip()
    if not ip:
        print("  no network address: skipped")
        return
    data = os.path.join(tmp, "remote")
    os.makedirs(data)
    key = "k" + os.urandom(10).hex()
    json.dump({"remote_key": key}, open(os.path.join(data, "settings.json"), "w"))
    port = free_port()
    log = open(os.path.join(tmp, "remote.log"), "w")
    proc = subprocess.Popen([BIN, "serve", "--model-url", f"http://127.0.0.1:{MPORT}/v1", "--data", data, "--host", ip,
                             "--port", str(port)], stdout=log, stderr=subprocess.STDOUT)
    base = f"http://{ip}:{port}"

    def call(method, path, body=None, headers=None):
        r = urllib.request.Request(base + path, data=json.dumps(body).encode() if body is not None else None,
                                   method=method, headers=headers or {})
        try:
            with urllib.request.urlopen(r, timeout=20) as resp:
                return resp.status, resp.headers, resp.read()
        except urllib.error.HTTPError as e:
            return e.code, e.headers, e.read()
    try:
        wait_for(lambda: socket.socket().connect_ex((ip, port)) == 0, 10, "the server on the network")
        check(call("GET", "/api/state")[0] == 401, "another computer needs the key")
        bearer = {"Authorization": f"Bearer {key}"}
        check(call("GET", "/api/state", headers={**bearer, "Origin": "http://evil.example"})[0] == 403,
              "pages of other sites are refused, key or not")
        check(call("GET", "/api/state", headers={"Authorization": "Bearer wrong-key-123"})[0] == 401, "a wrong key is refused")
        check(call("GET", "/api/state", headers=bearer)[0] == 200, "the key opens it")
        check(call("POST", "/api/login", {"key": "nope"})[0] == 401, "a wrong key does not log in")
        status, headers, _ = call("POST", "/api/login", {"key": key}, {"Origin": base})
        cookie = (headers.get("Set-Cookie") or "").split(";")[0]
        check(status == 200 and cookie == f"asterism_key={key}" and "HttpOnly" in headers.get("Set-Cookie", ""),
              f"the key page sets the cookie: {headers.get('Set-Cookie')}")
        check(call("GET", "/api/state", headers={"Cookie": "theme=dark; " + cookie, "Origin": base})[0] == 200,
              "the cookie opens it, from its own pages")
        st = call("GET", "/api/state", headers=bearer)[2]
        check(b'"remote":true' in st and key.encode() not in st, "the state says it is on, not the key")
        r = subprocess.run([BIN, "chat", "--url", base, "--key", key, "hello from afar"], capture_output=True, text=True,
                           timeout=30)
        check("Hello! You said: hello from afar" in r.stdout, f"asterism chat with the key: {r.stdout[-200:]} {r.stderr[-200:]}")
        r = subprocess.run([BIN, "chat", "--url", base, "hello"], capture_output=True, text=True, timeout=30)
        check(r.returncode != 0, "and not without")
    finally:
        proc.send_signal(signal.SIGTERM)
        proc.wait(15)
        log.close()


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
    Telegram.message("ask me")
    kb = wait_for(lambda: [b for b in Telegram.calls("sendMessage") if "q:" in json.dumps(b.get("reply_markup", ""))], 15,
                  "the question's buttons")
    rows = json.loads(kb[0]["reply_markup"])["inline_keyboard"] if kb and isinstance(kb[0]["reply_markup"], str) else \
        (kb[0]["reply_markup"]["inline_keyboard"] if kb else [])
    check([r[0]["text"] for r in rows] == ["red", "blue"], f"one button per option: {rows} {Telegram.texts()[-6:]}")
    Telegram.push(callback_query={"id": "cb2", "from": {"id": OWNER}, "data": rows[0][0]["callback_data"] if rows else ""})
    wait_for(lambda: any("Done: The user answered: red" in t for t in Telegram.texts()), 15, "the answer from the phone")
    Telegram.message("/status")
    wait_for(lambda: any(t.startswith("Project: Chat") for t in Telegram.texts()), 10, "/status")

    if shutil.which("ffmpeg"):   # a voice note: converted by ffmpeg, written out by the transcriber (a fake here)
        print("voice notes")
        note = os.path.join(DATA, "note.oga")
        subprocess.run(["ffmpeg", "-nostdin", "-loglevel", "error", "-f", "lavfi", "-i", "sine=frequency=440:duration=1",
                        "-c:a", "libopus", "-y", note], check=True)
        Telegram.files["V1"] = open(note, "rb").read()
        Telegram.message(voice={"file_id": "V1", "duration": 1})
        wait_for(lambda: any(t.startswith("Voice notes need a transcriber") for t in Telegram.texts()), 10, "no transcriber")
        whisper = os.path.join(DATA, "whisper.sh")
        open(whisper, "w").write('#!/bin/sh\nfor a; do [ "$p" = -f ] && { [ -s "$a" ] || exit 3; }; p=$a; done\n'
                                 'echo " hello from"; echo " a voice note"; echo noise >&2\n')
        os.chmod(whisper, 0o755)
        open(os.path.join(DATA, "model.bin"), "w").write("x")
        api.post("/api/settings", {"whisper": whisper, "whisper_model": os.path.join(DATA, "model.bin")})
        Telegram.message(voice={"file_id": "V1", "duration": 1})
        wait_for(lambda: any(t == "🎤 hello from a voice note" for t in Telegram.texts()), 15, "the note written out")
        wait_for(lambda: any("Hello! You said: hello from a voice note" in t for t in Telegram.texts()), 15,
                 "and sent like a message")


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

    passed = os.path.join(DATA, "passed.flag")   # every 10m until the tests pass
    u = api.post("/api/asters", {"name": "Tests", "project": project["id"], "schedule": "every 10m",
                                 "until": f"test -e {passed}", "prompt": "fix the tests"})
    check(u["until"] == f"test -e {passed}", "the until command is kept")
    api.post(f"/api/asters/{u['id']}/run")
    wait_for(lambda: [s for s in api.get("/api/sessions") if s.get("aster") == u["id"]], 10, "a run while it fails")
    api.idle([s for s in api.get("/api/sessions") if s.get("aster") == u["id"]][0]["id"])
    open(passed, "w").write("")
    api.post(f"/api/asters/{u['id']}/run")
    x = wait_for(lambda: (lambda x: x if not x["enabled"] else None)([x for x in api.get("/api/asters") if x["id"] == u["id"]][0]),
                 10, "the aster to stop")
    check("until command succeeded" in x["last_note"], f"it says why: {x['last_note']}")
    check(len([s for s in api.get("/api/sessions") if s.get("aster") == u["id"]]) == 1, "and the model was not woken")
    wait_for(lambda: any(t.startswith("⁂ Tests is done: test -e") for t in Telegram.texts()), 10, "the user is told")
    api.req("DELETE", f"/api/asters/{u['id']}")


def test_session_cleanup(api, project, folder):
    print("session files and private state")
    def create():
        data = api.post("/api/sessions", {"project": project["id"]})
        return f"/api/sessions/{data['session']['id']}", Path(data["files_dir"])

    path, files = create()
    other, other_files = create()
    kept = Path(folder) / "original.txt"
    kept.write_text("original")
    for route in [path, other]:
        api.post(route + "/files?name=original.txt", raw=kept.read_bytes())
    # Generated files, a nested tree, a dangling link, and private data outside files/.
    root = files.parent
    for name in ["files/report/plot.png", "files/.hidden", "undo/42/before", "jobs/1.log",
                 "notes.json", "context.txt", "messages.jsonl", "goal.json", "upload.tmp123"]:
        item = root / name
        item.parent.mkdir(parents=True, exist_ok=True)
        item.write_text("temporary")
    (files / "external").symlink_to(folder)
    (files / "missing").symlink_to(files / "absent")
    api.req("DELETE", path)
    check(not root.exists(), "session directory and all its contents removed")
    check(kept.read_text() == "original", "project files outside the session survive")
    check((other_files / kept.name).read_text() == "original", "another session's attachment survives")
    api.post(path + "/files?name=late.txt", raw=b"late", expect=404)
    api.post(path, {"title": "late"}, expect=404)
    check(not root.exists(), "late writes do not recreate the session")
    api.req("DELETE", other)
    check(not other_files.parent.exists(), "second session cleaned up")


def test_delete(api, project, folder):
    print("delete")
    pid = project["id"]
    data = Path(DATA)
    chat = api.post("/api/sessions", {"project": "chat"})
    chat_dir = Path(chat["files_dir"])
    (chat_dir / "keep.txt").write_text("another project")
    api.req("DELETE", "/api/projects/chat", expect=400)
    api.req("DELETE", f"/api/projects/{pid}/contents", expect=404)
    roots = []
    for title in ("First", "Second"):
        created = api.post("/api/sessions", {"project": pid, "title": title})
        files = Path(created["files_dir"])
        roots.append(files.parent)
        api.post(f"/api/sessions/{created['session']['id']}/files?name=attachment.txt", raw=b"private")
        (files / "generated").mkdir()
        (files / "generated" / "report.txt").write_text("private")
        (files / "work").symlink_to(folder)
    records = [data / "projects" / f"{pid}.json", data / "diary" / f"{pid}.txt",
               data / "allow" / f"{pid}.json", data / "memory" / f"{pid}.json"]
    for path in records[1:]:
        path.parent.mkdir(exist_ok=True)
        if not path.exists():
            path.write_text("[]")
    if hasattr(os, "geteuid") and os.geteuid() != 0:
        records[-1].parent.chmod(0o500)
        try:
            api.req("DELETE", f"/api/projects/{pid}", expect=500)
            check(records[0].is_file(), "project remains available for a cleanup retry")
        finally:
            records[-1].parent.chmod(0o700)
    api.req("DELETE", f"/api/projects/{pid}")
    check(not any(p.exists() for p in roots + records), "private files and all project records removed")
    check((chat_dir / "keep.txt").read_text() == "another project", "other project untouched")
    check(not [p for p in api.get("/api/state")["projects"] if p["id"] == project["id"]], "project gone")
    check(not api.get(f"/api/sessions?project={project['id']}"), "its sessions are gone")
    check(api.get("/api/asters") == [], "its asters are gone")
    check(os.path.isfile(os.path.join(folder, "hello.txt")), "its folder stays")
    api.req("DELETE", "/api/projects/chat/contents")
    check(not api.get("/api/sessions?project=chat") and not chat_dir.parent.exists(), "Chat cleared")
    check(api.post("/api/sessions", {})["session"]["project"] == "chat", "default Chat is still usable")


def main():
    global DATA
    tmp = tempfile.mkdtemp(prefix="asterism-e2e-")
    DATA = os.path.join(tmp, "data")
    os.makedirs(DATA)
    global MPORT
    mport, tport, port = free_port(), free_port(), free_port()
    MPORT = mport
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
        test_questions(api, sid)
        test_background(api, sid)
        test_goal(api, project)
        test_rewind(api, project)
        test_compaction(api, project)
        test_night(api, project)
        test_stop(api, sid)
        test_plan(api, sid)
        test_steer(api, sid)
        test_files(api, sid)
        test_pictures(api, sid, os.path.join(tmp, "proj"))
        test_tools(api, sid, os.path.join(tmp, "proj"))
        test_stalls(api, project, os.path.join(tmp, "proj"))
        test_priority(api, project)
        test_budgets(tmp, mport)
        test_loop(api, sid)
        test_search(api, sid)
        test_undo(api, sid, os.path.join(tmp, "proj"))
        test_cli(api, os.path.join(tmp, "proj"), port)
        test_remote(tmp)
        test_telegram(api)
        test_asters(api, project)
        test_session_cleanup(api, project, os.path.join(tmp, "proj"))
        test_delete(api, project, os.path.join(tmp, "proj"))
        openings = {json.dumps(r["messages"][0]) + json.dumps(r["tools"]) for i, r in enumerate(Model.requests) if i not in Model.odd}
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
