"""Embedded test_ui driver. Runs only inside the private bubblewrap namespace."""
import base64
import ctypes
import http.server
import json
import os
from pathlib import Path
import shlex
import socket
import struct
import subprocess as sp
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

args = json.load(sys.stdin.buffer)
kind = args.get("kind", "web")
width, height = args["width"], args["height"]
logfile = Path("/tmp/driver.log")
children = []


def project_path(value):
    # File tools report host paths. Only translate paths under the project
    # already mounted by the sandbox. Never add a mount for an argument.
    root = args["root"].rstrip("/")
    if value == root or value.startswith(root + "/"):
        return "/project" + value[len(root):]
    return value


def program():
    command = args["command"].strip()
    argv = json.loads(command) if command.startswith("[") else shlex.split(command)
    if not isinstance(argv, list) or not argv or not all(isinstance(s, str) for s in argv):
        raise ValueError("supply a command such as python3 app.py")
    return [project_path(s) for s in argv]


def start(*command):
    with logfile.open("ab") as log:
        proc = sp.Popen(command, stdin=sp.DEVNULL, stdout=log, stderr=log)
    children.append(proc)
    return proc


def run(*command, data=None):
    return sp.check_output(command, input=data, stderr=sp.PIPE, timeout=4)


def wait_for(check, reason, seconds=3):
    until = time.monotonic() + seconds
    while time.monotonic() < until:
        result = check()
        if result:
            return result
        time.sleep(.06)
    raise ValueError(reason)


def coords(value):
    x, y = map(int, value.split(","))
    if not (0 <= x < width and 0 <= y < height):
        raise ValueError("point outside viewport")
    return x, y


class ProjectFiles(http.server.SimpleHTTPRequestHandler):
    """Serve modules and fetch() on a fresh private origin, without directory listings."""
    def do_GET(self):
        if self.path == "/favicon.ico" and not Path("favicon.ico").exists():
            self.send_response(204)
            self.end_headers()
            return
        super().do_GET()

    def send_head(self):
        path = Path(self.translate_path(self.path)).resolve()
        if Path.cwd() not in path.parents or not path.is_file():
            self.send_error(404)
            return
        return super().send_head()

    def log_message(self, *args):
        pass


class Web:
    server = None
    route = ""

    def request(self, path, body=None, method=None):
        data = json.dumps(body).encode() if body is not None else None
        req = urllib.request.Request(self.base + self.route + path, data=data, method=method,
                                     headers={"Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(req, timeout=6) as response:
                return json.load(response)["value"]
        except urllib.error.HTTPError as error:
            raise ValueError(json.load(error)["value"]["message"][:400]) from None

    def js(self, code, *values):
        return self.request("/execute/sync", {"script": code, "args": values})

    def open(self):
        path = Path(project_path(args.get("path", "index.html"))).resolve()
        if not path.is_file() or Path.cwd() not in path.parents:
            raise ValueError("provide a local HTML file in the project")
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        self.base = f"http://127.0.0.1:{port}"
        start("chromedriver", f"--port={port}")

        def ready():
            try:
                return self.request("/status")
            except urllib.error.URLError:
                return False
        wait_for(ready, "ChromeDriver did not start")
        options = {"binary": "/usr/bin/chromium", "args": [
            "--headless", "--disable-dev-shm-usage", "--disable-background-networking",
            "--no-first-run", "--disable-extensions", "--disable-sync", "--remote-debugging-pipe"]}
        caps = {"browserName": "chrome", "goog:chromeOptions": options, "goog:loggingPrefs": {"browser": "ALL"}}
        result = self.request("/session", {"capabilities": {"alwaysMatch": caps}})
        self.route = "/session/" + result["sessionId"]
        self.request("/goog/cdp/execute", {"cmd": "Emulation.setDeviceMetricsOverride",
                     "params": {"width": width, "height": height, "deviceScaleFactor": 1, "mobile": width < 600}})
        if width < 600 or any(isinstance(s, str) and s.startswith("tap:") for s in args["steps"]):
            self.request("/goog/cdp/execute", {"cmd": "Emulation.setTouchEmulationEnabled",
                         "params": {"enabled": True}})
        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), ProjectFiles)
        threading.Thread(target=self.server.serve_forever, args=(.05,), daemon=True).start()
        url = f"http://127.0.0.1:{self.server.server_port}/" + urllib.parse.quote(str(path.relative_to(Path.cwd())))
        self.request("/url", {"url": url})
        time.sleep(.18)
        print(f"Chromium {width}x{height}: {self.js('return document.title')[:100]}")

    def snapshot(self):
        return base64.b64decode(self.request("/screenshot"))

    def text(self):
        return self.js("return document.body.innerText.slice(0,8192)")

    def send(self, op, value):
        if op in ("key", "text"):
            keys = {"space": " ", "enter": "\ue007", "escape": "\ue00c", "tab": "\ue004",
                    "backspace": "\ue003", "arrowleft": "\ue012", "arrowup": "\ue013",
                    "arrowright": "\ue014", "arrowdown": "\ue015"}
            if op == "key":
                if len(value) > 1 and value.lower() not in keys:
                    raise ValueError("unknown key " + value)
                value = keys.get(value.lower(), value)
            actions = [{"type": event, "value": char} for char in value for event in ("keyDown", "keyUp")]
            device = {"type": "key", "id": "kbd", "actions": actions}
        else:
            if "," in value and value.split(",")[0].strip().isdigit():
                x, y = coords(value)
            else:
                point = self.js("const el=document.querySelector(arguments[0]); if(!el)return null;"
                                "el.scrollIntoView({block:'center'});const r=el.getBoundingClientRect();"
                                "return [Math.floor(r.x+r.width/2),Math.floor(r.y+r.height/2)]", value)
                if not point:
                    raise ValueError("selector not found: " + value)
                x, y = point
            device = {"type": "pointer", "id": op, "parameters": {"pointerType": "touch" if op == "tap" else "mouse"},
                      "actions": [{"type": "pointerMove", "x": x, "y": y, "duration": 0, "origin": "viewport"},
                                  {"type": "pointerDown", "button": 0}, {"type": "pointerUp", "button": 0}]}
        self.request("/actions", {"actions": [device]})

    def verify(self):
        issues = self.request("/se/log", {"type": "browser"})
        errors = [x["message"][:300] for x in issues if x["level"] == "SEVERE"]
        if errors:
            raise ValueError("browser errors: " + repr(errors[:2]))
        if any(x["level"] == "WARNING" for x in issues):
            print("Browser warning:", next(x["message"][:160] for x in issues if x["level"] == "WARNING"))

    def close(self):
        if self.server:
            self.server.shutdown()
            self.server.server_close()
        if self.route:
            self.request("", method="DELETE")


class Terminal:
    def open(self):
        Path("/tmp/tmux.conf").write_text("set-option -gw remain-on-exit on\n")
        self.tmux("new-session", "-d", "-x", str(width), "-y", str(height), "-s", "test",
                  "env", *program())
        time.sleep(.25)

    def tmux(self, *cmd):
        return run("tmux", "-f", "/tmp/tmux.conf", *cmd)

    def snapshot(self):
        return self.tmux("capture-pane", "-p")

    def text(self):
        return self.snapshot().decode(errors="replace")

    def send(self, op, value):
        if op == "text":
            self.tmux("send-keys", "-l", "--", value)
        elif op == "key":
            self.tmux("send-keys", "--", value.removeprefix("Arrow"))
        else:
            raise ValueError("TUI accepts key and text")

    def exit_code(self):
        state = self.tmux("display-message", "-p", "#{pane_dead}:#{pane_dead_status}").strip()
        if state.startswith(b"0:"):
            return None
        code = state.partition(b":")[2]
        if not code.isdigit():
            raise ValueError("terminal process ended without an exit status")
        return int(code)

    def verify(self):
        code = self.exit_code()
        if code is not None:
            raise ValueError(f"TUI exited with {code} before verification; use exit:0 to check a clean exit")

    def close(self):
        self.tmux("kill-server")


class XInput:
    """Xwayland can have no physical seat in a nested headless compositor."""
    def __init__(self):
        self.x = ctypes.CDLL("libX11.so.6")
        self.test = ctypes.CDLL("libXtst.so.6")
        self.x.XOpenDisplay.restype = ctypes.c_void_p
        self.display = ctypes.c_void_p(self.x.XOpenDisplay(None))
        if not self.display:
            raise ValueError("private X display unavailable")

    def send(self, op, value):
        d = self.display
        if op == "click":
            x, y = coords(value)
            self.test.XTestFakeMotionEvent(d, -1, x, y, 0)
            for down in (1, 0):
                self.test.XTestFakeButtonEvent(d, 1, down, 0)
        elif op in ("key", "text"):
            for key in ([value] if op == "key" else value):
                if len(key) == 1 and 32 <= ord(key) <= 126:
                    symbol = ord(key)
                else:
                    symbol = self.x.XStringToKeysym(key.encode())
                code = self.x.XKeysymToKeycode(d, symbol)
                if not code:
                    raise ValueError("unsupported X11 key: " + key)
                shift = self.x.XKeycodeToKeysym(d, code, 1) == symbol
                modifier = self.x.XKeysymToKeycode(d, 0xffe1)
                if shift:
                    self.test.XTestFakeKeyEvent(d, modifier, 1, 0)
                for down in (1, 0):
                    self.test.XTestFakeKeyEvent(d, code, down, 0)
                if shift:
                    self.test.XTestFakeKeyEvent(d, modifier, 0, 0)
        else:
            raise ValueError("use click for native GUI")
        self.x.XSync(d, 0)


class Pointer:
    """A virtual mouse on our private Sway socket. A headless seat has no pointer."""
    def send(self, obj, opcode, *args):
        self.sock.sendall(struct.pack("=II", obj, (8 + 4 * len(args)) << 16 | opcode)
                          + struct.pack(f"={len(args)}I", *args))

    def __init__(self):
        self.sock = socket.socket(socket.AF_UNIX)
        self.sock.settimeout(2)
        self.sock.connect(os.path.join(os.environ["XDG_RUNTIME_DIR"], os.environ["WAYLAND_DISPLAY"]))
        self.send(1, 1, 2)  # wl_display.get_registry
        self.send(1, 0, 3)  # wl_display.sync
        interface = b"zwlr_virtual_pointer_manager_v1\0"
        with self.sock.makefile("rb") as stream:
            while True:
                obj, header = struct.unpack("=II", stream.read(8))
                opcode, length = header & 0xffff, header >> 16
                data = stream.read(length - 8)
                if obj == 3:
                    raise ValueError("Sway virtual pointer unavailable")
                if obj == 2 and opcode == 0 and data[8:8+len(interface)] == interface:
                    break
        # Bind the advertised manager at v1 and create a pointer on the default seat.
        name, size = struct.unpack_from("=II", data)
        words = (size + 3) // 4
        self.send(2, 0, name, size, *struct.unpack_from(f"={words}I", data, 8), 1, 4)
        self.send(4, 0, 0, 5)
        time.sleep(.1)

    def click(self, x, y):
        now = int(time.monotonic() * 1000) & 0xffffffff
        self.send(5, 1, now, x, y, width, height)  # motion_absolute
        self.send(5, 4)  # frame
        time.sleep(.05)
        for down in (1, 0):
            self.send(5, 2, now, 0x110, down)  # BTN_LEFT
            self.send(5, 4)


class Desktop:
    pointer = None
    xinput = None

    def open(self):
        os.environ.update(WLR_BACKENDS="headless", WLR_RENDERER="pixman", WLR_LIBINPUT_NO_DEVICES="1")
        conf = Path("/tmp/sway.cfg")
        conf.write_text(f"output * resolution {width}x{height}\nseat seat0 fallback true\n"
                        "xwayland force\ndefault_border none\nfocus_follows_mouse no\n")
        self.sway = start("sway", "-c", str(conf))
        runtime = Path(os.environ["XDG_RUNTIME_DIR"])
        ipc = wait_for(lambda: next(runtime.glob("sway-ipc*.sock"), None), "Sway did not start")
        display = wait_for(lambda: next((x for x in runtime.glob("wayland-*") if x.is_socket()), None),
                           "Wayland did not start")
        os.environ.update(SWAYSOCK=str(ipc), WAYLAND_DISPLAY=display.name)
        if Path("/usr/bin/Xwayland").exists():
            # A socket may exist before the compositor accepts X connections.
            xlib = ctypes.CDLL("libX11.so.6")
            xlib.XOpenDisplay.restype = ctypes.c_void_p

            def ready():
                for path in Path("/tmp/.X11-unix").glob("X*"):
                    name = ":" + path.name[1:]
                    conn = xlib.XOpenDisplay(name.encode())
                    if conn:
                        xlib.XCloseDisplay(ctypes.c_void_p(conn))
                        return name
            os.environ["DISPLAY"] = wait_for(ready, "Xwayland did not start", 5)
        self.app = start(*program())

        def mapped():
            self.verify()
            tree = json.loads(run("swaymsg", "-t", "get_tree", "-r"))
            def window(node):
                if node.get("pid"):
                    return node
                for key in ("nodes", "floating_nodes"):
                    for child in node.get(key, []):
                        found = window(child)
                        if found:
                            return found
            return window(tree)
        node = wait_for(mapped, "no application window appeared", 5)
        if node.get("window"):
            self.xinput = XInput()
        time.sleep(.3)

    def snapshot(self):
        return run("grim", "-")

    def text(self):
        return run("tesseract", "stdin", "stdout", "--psm", "11", data=self.snapshot()).decode(errors="replace")

    def send(self, op, value):
        if op == "key":
            value = {"Enter": "Return", "Space": "space", "Backspace": "BackSpace"}.get(value, value.removeprefix("Arrow"))
        if self.xinput:
            return self.xinput.send(op, value)
        if op == "key":
            run("wtype", "-s", "150", "-k", value, "-s", "100")
        elif op == "text":
            run("wtype", "-s", "150", "--", value)
        elif op == "click":
            if self.pointer is None:
                self.pointer = Pointer()
            self.pointer.click(*coords(value))
        else:
            raise ValueError("use click for native GUI")

    def exit_code(self):
        return self.app.poll()

    def verify(self):
        if self.app.poll() is not None:
            raise ValueError(f"app exited with {self.app.returncode}")

    def close(self):
        if self.pointer:
            self.pointer.sock.close()
        if self.xinput:
            self.xinput.x.XCloseDisplay(self.xinput.display)


def exercise(driver):
    steps = args.get("steps")
    if not isinstance(steps, list) or not 1 <= len(steps) <= 48 or not all(isinstance(s, str) for s in steps):
        raise ValueError("steps must contain 1 to 48 actions and checks")
    driver.open()
    inputs = checks = 0
    before = None
    pending = False
    for i, step in enumerate(steps, 1):
        if not isinstance(step, str) or len(step) > 512:
            raise ValueError(f"invalid step {i}")
        op, _, value = step.partition(":")
        if step == "inspect":
            visible = driver.text()
            print("Visible:", visible[:1000].rstrip() if kind == "tui" else " ".join(visible.split())[:500])
            if kind == "web":
                print("Controls:", driver.js("""
                    return [...document.querySelectorAll('button,input,select,a,canvas,[role=button]')]
                      .filter(e=>e.getClientRects().length).slice(0,12).map(e=>{
                        const r=e.getBoundingClientRect();
                        return (e.id?'#'+e.id:e.localName)+'@'+Math.round(r.x+r.width/2)+','+Math.round(r.y+r.height/2);
                      }).join(' ').slice(0,300)
                """))
            continue
        if op == "wait":
            time.sleep(min(5, max(0, int(value) / 1000)))
            continue
        if op in ("key", "text", "click", "tap") and value:
            if op == "key":
                if value.startswith("Key") and len(value) == 4 and value[-1].isalpha():
                    value = value[-1].lower()
                elif value.startswith("Digit") and len(value) == 6 and value[-1].isdigit():
                    value = value[-1]
                value = {"Spacebar": "Space", "Esc": "Escape", "Return": "Enter"}.get(value, value)
            before = driver.snapshot() if "changed" in steps[i:] else None
            driver.send(op, value)
            pending = True
            inputs += 1
            time.sleep(.08)
            continue
        if step == "exit:0" and kind != "web" and i == len(steps):
            def exited():
                code = driver.exit_code()
                if code is None:
                    return False
                if code != 0:
                    raise ValueError(f"app exited with {code}, expected 0")
                return True
            wait_for(exited, "app still running; omit quit keys unless testing exit")
            print(f"PASS {i}: clean exit")
            print(f"{kind}: {inputs} inputs, {checks + 1} checks")
            return
        if op == "changed" and before is not None:
            if kind == "web" and not any(s.startswith(("expect:", "assert:")) for s in steps[i:]):
                raise ValueError("animation can change by itself; follow changed with expect or assert")
            wait_for(lambda: driver.snapshot() != before, "screen did not change")
        elif op == "expect" and value.strip():
            def matches():
                text = driver.text()
                return value.casefold() in text.casefold() if kind == "gui" else value in text
            wait_for(matches, "missing visible text " + repr(value))
        elif op == "assert" and value and kind == "web":
            wait_for(lambda: driver.js("return (" + value + ") === true"), "assertion false: " + value)
        else:
            raise ValueError(f"unknown or incomplete step {i}: {step}")
        print(f"PASS {i}: {step[:140]}")
        checks += 1
        pending = False
    if steps == ["inspect"]:
        driver.verify()
        return
    if not checks or pending:
        raise ValueError("end with an assertion; omit cleanup keys, the driver stops the app. Use exit:0 to test GUI/TUI exit.")
    driver.verify()
    print(f"{kind}: {inputs} inputs, {checks} checks")
    if kind == "web":
        taps = sum(step.startswith("tap:") for step in steps)
        if taps:
            print(f"Touch gestures: {taps}")
        elif any(step.startswith("click:") for step in steps):
            print("Mouse only. Touch untested. Use tap: instead of click: to test touch.")


driver = {"web": Web, "gui": Desktop, "tui": Terminal}[kind]()
status = 1
try:
    exercise(driver)
    status = 0
except Exception as error:
    print("FAIL:", str(error)[:450])
    if isinstance(error, sp.CalledProcessError):
        print(error.stderr.decode(errors="replace")[-240:])
    if logfile.exists() and not (kind == "web" and driver.route):
        with logfile.open("rb") as log:
            log.seek(max(0, logfile.stat().st_size - 320))
            print(log.read(320).decode(errors="replace"))
finally:
    try:
        if status:
            print("Last screen:", " ".join(driver.text().split())[-320:])
        if args.get("capture") and kind != "tui":
            with open("/capture.png", "wb") as f:
                f.write(driver.snapshot())
    except Exception as error:
        print("Snapshot unavailable:", str(error)[:160])
    try:
        driver.close()
    except Exception:
        pass
    for proc in reversed(children):
        if proc.poll() is None:
            proc.kill()
        proc.wait()
sys.exit(status)
