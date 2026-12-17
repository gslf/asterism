"""Embedded by shell.c. Only this fixed script is code. The remainder of stdin is JSON."""
import fcntl
import json
import os
import pty
import re
import select
import shlex
import struct
import subprocess
import sys
import termios
import time

children = {}
screens = {}
ansi = re.compile(rb"\x1b\[[0-?]*[ -/]*[@-~]")
home = re.compile(rb"\x1b\[(?:1;1)?[Hf]")
rows, cols = 24, 80
warned = set()


def check_frame(name, raw):
    # Only flag simple top-to-bottom repaints. General cursor movement,
    # scrolling regions and autowrap require a full terminal emulator.
    if name in warned or b"\x1b[?1049h" not in raw:
        return
    for frame in home.split(raw)[1:]:
        if frame.count(b"\n") < rows:
            continue
        if re.search(rb"\x1b\[[0-9;?]*[A-HSTdfLMr]", frame):
            continue
        print(f"WARNING: {name} full-screen repaint emits at least {rows} line feeds "
              f"from row 1 in a {rows}-row terminal. This can scroll the title away. "
              "Check for an extra newline after the last row.", flush=True)
        warned.add(name)
        return


def diagnostic(raw):
    # A full repaint can put twenty empty framed rows after the actual error.
    # Keep the latest occurrence of each meaningful line, in screen order.
    lines = {}
    for row in ansi.sub(b"", raw).decode(errors="replace").splitlines():
        row = " ".join(row.split())
        if row.strip(" |│┃║"):
            lines.pop(row, None)
            lines[row] = None
    return "\n".join(lines)[-600:]


def start(label, command):
    master, slave = pty.openpty()
    try:
        argv = shlex.split(command)
        if not argv:
            raise ValueError(f"{label} command is empty")
        # Never pass a one-terminal check solely on the line discipline's echo.
        attrs = termios.tcgetattr(slave)
        attrs[3] &= ~termios.ECHO
        termios.tcsetattr(slave, termios.TCSANOW, attrs)
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
        proc = subprocess.Popen(argv, stdin=slave, stdout=slave, stderr=slave,
                                env=dict(os.environ, TERM="xterm-256color"))
    finally:
        os.close(slave)
    children[label] = (master, proc)
    screens[label] = b""
    pump(0.4)


def pump(seconds, target=None, expected=None):
    until = time.monotonic() + seconds
    fds = {fd: name for name, (fd, _) in children.items()}
    while time.monotonic() < until:
        left = max(0, until - time.monotonic())
        for fd in select.select(list(fds), [], [], left)[0]:
            name = fds[fd]
            try:
                data = os.read(fd, 8192)
            except OSError:
                data = b""
            if not data:
                raise ValueError(f"{name} exited (status {children[name][1].poll()})")
            screens[name] = (screens[name] + data)[-16384:]
            check_frame(name, screens[name])
            if name == target and expected in ansi.sub(b"", screens[name]):
                print(f"PASS: {target} displayed {expected.decode()!r}", flush=True)
                return
    if target:
        raise ValueError(f"{target} did not display {expected.decode()!r} within 4 s")


def exchange(sender, line, target, expected):
    pump(0.1)
    screens[target] = b""
    data = line.encode() + b"\r"
    if os.write(children[sender][0], data) != len(data):
        raise ValueError("short terminal write")
    pump(4, target, expected.encode())


try:
    args = json.load(sys.stdin.buffer)
    if args.get("peer"):
        start("peer", args["peer"])
    start("command", args["command"])
    exchange("command", args["send"], "peer" if args.get("peer") else "command",
             args.get("expect") or args["send"])
    if args.get("reply"):
        exchange("peer", args["reply"], "command", args["reply"])
except (ValueError, OSError) as exc:
    print(f"FAIL: {exc}")
    for label, raw in screens.items():
        print(f"{label} output: {diagnostic(raw)!r}")
    sys.exit(1)
finally:
    for fd, child in children.values():
        child.kill()
        os.close(fd)
        child.wait()
