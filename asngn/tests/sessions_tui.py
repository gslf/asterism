"""Projects, sessions and the menu, driven with real keys in a real terminal.

No model is needed: nothing is sent. The screen is rebuilt from what the
program writes, and the files it leaves are checked too."""
import fcntl
import os
import pty
import re
import select
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import termios
import time

W, H = 110, 30
CSI = re.compile(r"\x1b\[([0-9;?]*)([A-Za-z])")


class Screen:
    """The few sequences the program writes: clear, cursor position, colors."""

    def __init__(self):
        self.cells = [[" "] * W for _ in range(H)]
        self.x = self.y = 0
        self.rest = ""

    def feed(self, text):
        text = self.rest + text
        self.rest = ""
        i = 0
        while i < len(text):
            ch = text[i]
            if ch == "\x1b":
                m = CSI.match(text, i)
                if m is None:
                    if len(text) - i < 16:  # cut mid-sequence: wait for the rest
                        self.rest = text[i:]
                        return
                    i += 1
                    continue
                args, cmd = m.group(1), m.group(2)
                if cmd == "H":
                    row, _, col = args.partition(";")
                    self.y, self.x = int(row or 1) - 1, int(col or 1) - 1
                elif cmd == "J":
                    self.cells = [[" "] * W for _ in range(H)]
                i = m.end()
            elif ch >= " ":
                if 0 <= self.y < H and 0 <= self.x < W:
                    self.cells[self.y][self.x] = ch
                self.x += 1
                i += 1
            else:
                i += 1

    def text(self):
        return "\n".join("".join(row).rstrip() for row in self.cells)


class Terminal:
    def __init__(self, argv, env):
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            os.execve(argv[0], argv, env)
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack("HHHH", H, W, 0, 0))
        self.screen = Screen()
        self.received, self.last = 0, b""
        self.decoder = __import__("codecs").getincrementaldecoder("utf-8")("replace")

    def pump(self, seconds):
        end = time.time() + seconds
        while time.time() < end:
            ready, _, _ = select.select([self.fd], [], [], 0.05)
            if not ready:
                continue
            try:
                data = os.read(self.fd, 65536)
            except OSError:
                return
            if not data:
                return
            self.received += len(data)
            self.last = data[-120:]
            self.screen.feed(self.decoder.decode(data))

    def keys(self, text):
        os.write(self.fd, text.encode())
        self.pump(0.15)

    def expect(self, what, timeout=10):
        end = time.time() + timeout
        while time.time() < end:
            if what in self.screen.text():
                return
            self.pump(0.1)
        raise AssertionError(f"{what!r} is not on screen:\n{self.screen.text()}\n{self.stacks()}")

    def stacks(self):
        """Where the program is right now (macOS): says what it waits for.
        Its output keeps being read meanwhile, so the sample shows the program
        as it was, not one held up by a full terminal."""
        if not shutil.which("sample"):
            return ""
        before = self.received
        state = termios.tcgetattr(self.fd)
        run = subprocess.Popen(["sample", str(self.pid), "2", "-mayDie"], stdout=subprocess.PIPE,
                               stderr=subprocess.DEVNULL, text=True)
        lines = []
        reader = threading.Thread(target=lambda: lines.extend(run.stdout.read().splitlines()))
        reader.start()
        while reader.is_alive():
            self.pump(0.1)
        reader.join()
        run.wait()
        head = (f"terminal: iflag {state[0]:#x} lflag {state[3]:#x}; bytes read {self.received}, "
                f"{self.received - before} of them while sampling; last: {self.last!r}")
        return "\n".join([head] + lines[:70])

    def gone(self, what, timeout=10):
        end = time.time() + timeout
        while time.time() < end:
            if what not in self.screen.text():
                return
            self.pump(0.1)
        raise AssertionError(f"{what!r} is still on screen:\n{self.screen.text()}")

    def wait_exit(self, timeout=15):
        end = time.time() + timeout
        while time.time() < end:
            self.pump(0.1)
            pid, status = os.waitpid(self.pid, os.WNOHANG)
            if pid != 0:
                return os.waitstatus_to_exitcode(status)
        os.kill(self.pid, 9)
        raise AssertionError("asterism did not quit")


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def main():
    exe = sys.argv[1]
    # The screen shows the folder as the engine resolved it, on one line when
    # it is short: /tmp, not the long per-user folder macOS gives, and with
    # its links followed (/tmp is /private/tmp there).
    root = os.path.realpath(tempfile.mkdtemp(prefix="at-", dir="/tmp"))
    env = dict(os.environ, TERM="xterm-256color", LANG="C.UTF-8", LC_ALL="C.UTF-8")
    sessions = os.path.join(root, "sessions")
    t = Terminal([exe, "--root", root, "--allow-degraded"], env)
    try:
        fcntl.ioctl(t.fd, termios.TIOCSWINSZ, struct.pack("HHHH", H, W, 0, 0))
        t.expect("Ctrl+X opens the menu")
        t.expect("no project, no folder")  # "main" belongs to no project

        # the menu lists everything; a letter runs an entry
        t.keys("\x18")
        t.expect("New session")
        t.expect("Settings")
        t.expect("a letter runs it")
        t.keys("\x1b")
        t.gone("a letter runs it")

        # a new project: its folder, and its first session, named after it
        t.keys("\x18p")
        t.expect("A project is a folder.")
        t.keys("My App\r")  # typed freely, taken as a valid name
        t.expect("my-app/my-app")
        t.expect("working in")
        folder = os.path.join(root, "projects", "my-app")
        assert os.path.isdir(folder), os.listdir(root)
        assert 'name: "my-app"' in read(os.path.join(root, "projects.xcdn"))
        assert 'project: "my-app"' in read(os.path.join(sessions, "my-app", "session.xcdn"))

        # a second session of the project works in the same folder
        t.pump(1.2)  # the list is newest first, to the second
        t.keys("\x18n")
        t.expect("A session in project my-app.")
        t.keys("second\r")
        t.expect("my-app/second")
        t.expect(folder)
        assert 'project: "my-app"' in read(os.path.join(sessions, "second", "session.xcdn"))

        # a name that is taken is refused inside the form; nothing is lost
        t.keys("\x18n")
        t.keys("second\r")
        t.expect("A session named second exists already.")
        t.keys("\x1b")

        # a chat: no project, no folder, and it only talks
        t.keys("\x18c")
        t.expect("A session outside any project.")
        t.keys("notes\r")
        t.expect("no project, no folder")
        t.expect("chat/chat")  # its mode and its safety profile, in the header
        manifest = read(os.path.join(sessions, "notes", "session.xcdn"))
        assert 'project: "my-app"' not in manifest, manifest

        # the sidebar: chats, then each project with its sessions
        t.keys("\x02")
        t.expect("CHATS")
        t.expect("PROJECTS")
        t.expect("Enter open")
        text = t.screen.text()
        assert text.index("CHATS") < text.index("● notes") < text.index("PROJECTS"), text
        t.keys("\x1b[F\r")  # End: the oldest session of the last project
        t.expect("my-app/my-app")
        t.gone("Enter open")  # the keys are the prompt's again; the sidebar stays
        t.expect("C-b here")

        # deleting the session on screen asks first, then moves to its neighbour
        t.keys("\x18d")
        t.expect("Delete session my-app?")
        t.keys("\r")  # Enter is not a yes
        t.expect("Delete session my-app?")
        t.keys("y")
        t.expect("my-app/second")
        assert not os.path.exists(os.path.join(sessions, "my-app"))
        assert os.path.isdir(folder)  # the project and its folder are untouched

        # settings apply at once
        t.keys("\x18,")
        t.expect("THIS SESSION")
        t.expect("SCREEN, REMEMBERED")
        t.keys("\x1b[C")  # Right: the next mode
        t.expect("< automate >")
        t.keys("\x1b[D")
        t.expect("< coding >")
        t.keys("\x1b")
        t.gone("THIS SESSION")

        # the answer cache is emptied from the menu, after a yes
        t.keys("\x18f")
        t.expect("Forget the answers kept for reuse?")
        t.keys("y")
        t.expect("cached answers forgotten")

        # the keys window lists keys only: there are no typed commands
        t.keys("\x18h")
        t.expect("Ctrl+B       sessions sidebar")
        assert "/session" not in t.screen.text(), t.screen.text()
        t.keys("\x1b")

        # removing a project takes its sessions with it and keeps its folder
        t.keys("\x18x")
        t.expect("Remove project my-app and its 1 session?")
        t.keys("y")
        t.expect("removed with its 1")
        t.expect("no project, no folder")  # back in the last chat
        assert os.path.isdir(folder)
        assert not os.path.exists(os.path.join(sessions, "second"))
        assert os.path.isdir(os.path.join(sessions, "notes"))
        assert "my-app" not in read(os.path.join(root, "projects.xcdn"))

        t.keys("\x18q")
        assert t.wait_exit() == 0
        # what was chosen on screen is kept for the next run
        assert "sessions: true" in read(os.path.join(root, "tui.xcdn"))
    finally:
        try:
            os.kill(t.pid, 9)
        except OSError:
            pass
        shutil.rmtree(root, ignore_errors=True)


main()
