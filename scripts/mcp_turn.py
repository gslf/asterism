"""Run agent turns through `asterism mcp`, from a script or a test.

    from mcp_turn import Agent
    with Agent(exe, root, allow_tools=True) as agent:
        outcome, answer, events = agent.turn("probe", "List the files.")

As a command it runs one turn and prints the answer:

    mcp_turn.py <asterism> --root <dir> [--workspace <dir>] [--session <name>]
                [--allow-tools] <message>
"""
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
import time

# asngn_stream_kind, in order (asngn.h)
KINDS = ["output", "reasoning", "note", "thinking", "draft", "tool start", "tool input",
         "tool", "result", "plan", "model wait"]


def allowing_config(root, config):
    """A copy of the configuration in which the MCP server may run tools
    without asking; returns its path."""
    source = config or os.path.join(root, "config.xcdn")
    text = open(source, encoding="utf-8").read() if os.path.exists(source) else "#asngn_config {\n}\n"
    if re.search(r"\bmcp\s*:", text):
        if re.search(r"\bmcp\s*:\s*\{[^}]*autoconfirm", text):
            text = re.sub(r'(\bmcp\s*:\s*\{[^}]*autoconfirm\s*:\s*)"[a-z]+"', r'\1"allow"', text)
        else:
            text = re.sub(r"(\bmcp\s*:\s*\{)", r'\1 autoconfirm: "allow",', text, count=1)
    else:
        end = text.rstrip().rfind("}")
        text = text[:end] + '  mcp: { autoconfirm: "allow" },\n}\n'
    handle, path = tempfile.mkstemp(prefix="asterism-config-", suffix=".xcdn")
    with os.fdopen(handle, "w", encoding="utf-8") as f:
        f.write(text)
    return path


class Agent:
    def __init__(self, exe, root, workspace=None, config=None, allow_tools=False, degraded=False):
        self.temp = allowing_config(root, config) if allow_tools else None
        command = [exe, "mcp", "--root", root]
        if self.temp or config:
            command += ["--config", self.temp or config]
        if workspace:
            command += ["--workspace", workspace]
        if degraded:
            command += ["--allow-degraded"]
        self.proc = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, text=True, encoding="utf-8")
        self.next_id = 0
        self.request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
                                    "clientInfo": {"name": "mcp-turn", "version": "1"}})

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def close(self):
        if self.proc.poll() is None:
            self.proc.stdin.close()
            try:
                self.proc.wait(timeout=30)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        if self.temp:
            os.unlink(self.temp)
            self.temp = None

    def request(self, method, params):
        self.next_id += 1
        self.proc.stdin.write(json.dumps({"jsonrpc": "2.0", "id": self.next_id,
                                          "method": method, "params": params}) + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        if not line:
            raise RuntimeError("asterism mcp stopped: " + self.proc.stderr.read()[-2000:])
        return json.loads(line)

    def call(self, tool, arguments):
        """One tool call; returns (failed, payload)."""
        result = self.request("tools/call", {"name": tool, "arguments": arguments})["result"]
        return result["isError"], json.loads(result["content"][0]["text"])

    def turn(self, session, message, timeout=600):
        """One turn; returns (outcome, answer, events), each event "kind: text"
        as the turn reported it, in order."""
        failed, task = self.call("agent_submit", {"session": session, "message": message})
        if failed:
            return task.get("error", "error"), task.get("message", ""), []
        events, cursor, end = [], 0, time.time() + timeout
        while True:
            failed, poll = self.call("agent_poll", {"task_id": task["task_id"], "cursor": cursor})
            if failed:
                return poll.get("error", "error"), poll.get("message", ""), events
            events += [f'{KINDS[e["kind"]]}: {e["text"]}' for e in poll["events"]]
            cursor = poll["next_cursor"]
            if poll["done"]:
                self.call("agent_release", {"task_id": task["task_id"]})
                return poll["outcome"], poll["answer"], events
            if time.time() > end:
                self.call("agent_cancel", {"task_id": task["task_id"]})
                return "timeout", "", events
            time.sleep(0.05)


def main():
    parser = argparse.ArgumentParser(description="Run one agent turn and print the answer.")
    parser.add_argument("exe")
    parser.add_argument("message")
    parser.add_argument("--root", required=True)
    parser.add_argument("--workspace")
    parser.add_argument("--session", default="main")
    parser.add_argument("--allow-tools", action="store_true")
    parser.add_argument("--timeout", type=float, default=3600)
    args = parser.parse_args()
    with Agent(args.exe, args.root, workspace=args.workspace, allow_tools=args.allow_tools) as agent:
        outcome, answer, events = agent.turn(args.session, args.message, args.timeout)
    for event in events:
        if not event.startswith(("thinking:", "draft:", "tool input:", "output:")):
            print(event, file=sys.stderr)
    print(answer)
    if outcome != "ASNGN_OK":
        print(f"asterism: {outcome}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
