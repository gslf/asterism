"""A long task on a slow local model, end to end, as its user sees it.

A scripted OpenAI-compatible server stands in for the model. It streams the
way real servers do: reasoning first, then the tool call piece by piece. The
script is a small coding task: a plan, a file written in two parts, and in
the middle one response that runs into the output limit while the server
still reports its call as complete. The real `asterism` runs it with the
real tools; its progress output is read from a terminal.

It checks that the plan and every call are shown as they happen, that the
cut response writes nothing and the model is told, and that the file ends
up complete.

usage: live_e2e.py <asterism> <packages-dir>
"""
import json
import os
import shutil
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "scripts"))
from mcp_turn import Agent  # noqa: E402

PART_1 = "#include <stdio.h>\n\nint main(void)\n{\n"
PART_2 = '    puts("hello");\n    return 0;\n}\n'


def name_of(request, tool):
    """The function name the harness gave a tool ("fs.write" -> "fs_write")."""
    for v in request["tools"]:
        f = v["function"]
        if f["description"].startswith(tool + ":") or f["name"] == tool:
            return f["name"]
    raise AssertionError(f"{tool} is not offered: {[v['function']['name'] for v in request['tools']]}")


def script(n, request):
    """(reasoning, calls, text, cut) for the n-th request with tools."""
    write = name_of(request, "fs.write")
    plan = name_of(request, "asterism_plan")
    if n == 0:
        return "A file in two parts. Plan first.", [
            (plan, {"steps": ["Write the top of hello.c", "Add the body", "Report"]})], "", False
    if n == 1:
        return "The top.", [(write, {"path": "hello.c", "content": PART_1, "mode": "create"})], "", False
    if n == 2:  # too much in one response: it stops in the middle of the content
        return "All the rest at once.", [
            (write, {"path": "hello.c", "content": PART_1 + "    puts(\"hel", "mode": "overwrite"})], "", True
    if n == 3:
        return "Smaller.", [(plan, {"current": 2}),
                            (write, {"path": "hello.c", "content": PART_2, "mode": "append"})], "", False
    if n == 4:
        return "", [(plan, {"current": 4})], "", False
    return "", [], "hello.c is written in two parts.", False


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def chunk(self, delta=None, finish=None, usage=None):
        body = {"choices": [] if usage else [{"index": 0, "delta": delta or {}, "finish_reason": finish}]}
        if usage:
            body["usage"] = usage
        self.wfile.write(("data: " + json.dumps(body) + "\n\n").encode())
        self.wfile.flush()

    def do_POST(self):
        try:
            request = json.loads(self.rfile.read(int(self.headers["content-length"])))
            assert request.get("stream") is True, "the harness must ask for a stream"
            server = self.server
            if os.environ.get("LIVE_E2E_DEBUG"):
                print("request:", request.get("tool_choice"), request.get("max_tokens"),
                      repr(request["messages"][-1]["content"])[:400], file=sys.stderr, flush=True)
            if request.get("tool_choice") == "none":  # the response pass
                reasoning, calls, text, cut = "", [], "hello.c is written in two parts.", False
            else:
                with server.lock:
                    n = len(server.requests)
                    server.requests.append(request)
                reasoning, calls, text, cut = script(n, request)
            self.send_response(200)
            self.send_header("content-type", "text/event-stream")
            self.end_headers()
            self.chunk({"role": "assistant", "content": ""})
            for word in reasoning.split(" "):
                if word:
                    self.chunk({"reasoning_content": word + " "})
            for word in text.split(" "):
                if word:
                    self.chunk({"content": word + " "})
            for index, (name, args) in enumerate(calls):
                encoded = json.dumps(args)
                self.chunk({"tool_calls": [{"index": index, "id": f"call_{len(server.requests)}_{index}",
                                            "type": "function", "function": {"name": name, "arguments": ""}}]})
                for at in range(0, len(encoded), 24):
                    self.chunk({"tool_calls": [{"index": index, "function": {"arguments": encoded[at:at + 24]}}]})
            self.chunk(finish="tool_calls" if calls else "stop")
            # A cut response used every token it was allowed.
            self.chunk(usage={"prompt_tokens": 900, "completion_tokens": request["max_tokens"] if cut else 60})
            self.wfile.write(b"data: [DONE]\n\n")
        except Exception as error:  # reported by the test, not swallowed by the server
            self.server.errors.append(repr(error))
            raise


def main():
    exe, packages = sys.argv[1], sys.argv[2]
    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server.requests, server.errors, server.lock = [], [], threading.Lock()
    threading.Thread(target=server.serve_forever, daemon=True).start()
    root = tempfile.mkdtemp(prefix="asterism-live-")
    try:
        shutil.copytree(packages, os.path.join(root, "tools"))
        with open(os.path.join(root, "astools.xcdn"), "w") as f:
            f.write('#astools_config { registry: { paths: [ { path: "tools", trust: "standard" } ],'
                    ' watch: "off", pinning: "off" }, workspace: { root: "." },'
                    ' grants: { workspace_access: "read-write" } }\n')
        with open(os.path.join(root, "config.xcdn"), "w") as f:
            f.write(f'''#asngn_config {{
  models: {{
    max_resident: 1,
    pool: [ {{ id: "m", backend: "openai", provider: "generic",
              base_url: "http://127.0.0.1:{server.server_address[1]}/v1",
              model: "slow", ctx: 65536, bytes_per_token: 3.0 }} ],
    roles: {{ router: "m", planner: "m", generator: "m", compressor: "m",
              adapter: "m", judge: "m", embedder: "" }},
  }},
  routing: {{ classifier: "off", native_actions: true }},
  validation: {{ judge: "off" }},
  cache: {{ enable: false, tool_cache: false }},
  integration: {{
    asper: {{ enable: false }},
    astools: {{ enable: true, root: "tools", config: "astools.xcdn", workspace: "session",
               tool_limit: 58, tool_schema_bytes: 131072, core: "fs.read fs.write fs.list" }},
  }},
}}
''')
        with Agent(exe, root, allow_tools=True, degraded=True) as agent:
            outcome, answer, events = agent.turn("live", "Write hello.c, a C program that prints hello.", 120)
        shown = "\n".join(events)
        assert not server.errors, server.errors
        assert outcome == "ASNGN_OK", shown[-3000:]

        # What the user saw, in order: the plan, each call, how it ended.
        steps = ["plan: [>] Write the top of hello.c\n[ ] Add the body\n[ ] Report",
                 "tool: fs.write path=hello.c content=",
                 "result: ok: {bytes_written: %d}" % len(PART_1),
                 "note: The response reached the output limit",
                 "plan: [x] Write the top of hello.c\n[>] Add the body\n[ ] Report",
                 "result: ok: {bytes_written: %d}" % len(PART_2),
                 "plan: [x] Write the top of hello.c\n[x] Add the body\n[x] Report"]
        at = 0
        for step in steps:
            found = shown.find(step, at)
            assert found >= 0, f"not shown, or out of order: {step!r}\n---\n{shown}"
            at = found + len(step)
        assert "two parts" in answer, answer

        # The cut response wrote nothing; the file is whole.
        path = os.path.join(root, "sessions", "live", "workspace", "hello.c")
        with open(path) as f:
            assert f.read() == PART_1 + PART_2

        # The model was told once, in the request after the cut, and reads its plan back.
        states = [r["messages"][-1]["content"] for r in server.requests]
        assert "was cut off at the" in states[3], states[3]
        assert "was cut off at the" not in states[4], states[4]
        assert "1 done: Write the top of hello.c; 2 now: Add the body;" in states[4], states[4]
        assert "Plan: none." in states[0], states[0]
        # No fixed ceiling: the model may use what its context still holds.
        assert all(r["max_tokens"] > 8192 for r in server.requests), [r["max_tokens"] for r in server.requests]
        print(shown)
    finally:
        server.shutdown()
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    main()
