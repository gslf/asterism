"""Offline desktop install and upgrade smoke test, isolated from the real account."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import tarfile
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request

REPO = Path(__file__).resolve().parents[1]
VERSION = subprocess.check_output([REPO / "asterism", "--version"], text=True).strip()
ARCHIVE = "asterism-linux-x64.tar.gz"


def wait(fn):
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        try:
            if result := fn():
                return result
        except (OSError, ValueError):
            pass
        time.sleep(.1)
    raise AssertionError(f"Timed out waiting for {fn}")


def script(path, body):
    path.write_text("#!/bin/sh\nset -eu\n" + body)
    path.chmod(0o755)


def test(home, occupied):
    root, fake = home / "Asterism % test", home / "fake"
    fake.mkdir()
    env = dict(os.environ, HOME=str(home), ASTERISM_DIR=str(root), XDG_DATA_HOME=str(home / "data"),
               ASTERISM_PORT=str(occupied), PATH=f"{fake}:{os.environ['PATH']}")
    env.pop("ASTERISM_NO_BROWSER", None)
    env.pop("ASTERISM_INSTALL_ROOT", None)
    script(fake / "xdg-open", 'echo "$1" >> "$HOME/opened"\n')
    script(fake / "curl", '''
while [ "$1" != -o ]; do shift; done
case "$3" in
    https://github.com/gslf/asterism/releases/latest/download/VERSION) cp "$HOME/VERSION" "$2";;
    https://github.com/gslf/asterism/releases/download/v*) cp "$HOME/${3##*/}" "$2";;
    *) exit 1;;
esac
''')
    pkg = home / "asterism"
    pkg.mkdir()
    for name in ["asterism-launch", "install.sh", "asterism.svg"]:
        shutil.copy(REPO / name, pkg)

    def package(version, broken=False):
        if broken:
            script(pkg / "asterism", f'[ "$1" = --version ] && echo {version} || exit 1\n')
        else:
            shutil.copy(REPO / ("asterism" if version == VERSION else "build/asterism-next"), pkg / "asterism")
        (home / "VERSION").write_text(version + "\n")
        with tarfile.open(home / ARCHIVE, "w:gz", compresslevel=1) as archive:
            archive.add(pkg, "asterism")
        digest = hashlib.sha256((home / ARCHIVE).read_bytes()).hexdigest()
        (home / "SHA256SUMS").write_text(f"{digest}  {ARCHIVE}\n")

    package(VERSION)
    for _ in range(2):
        subprocess.run(["sh"], input=(REPO / "install.sh").read_bytes(), env=env, check=True)
    desktop = home / "data/applications/io.github.gslf.asterism.desktop"
    assert 'Exec="' + str(root).replace("%", "%%") + '/asterism-launch"' in desktop.read_text()
    if shutil.which("desktop-file-validate"):
        subprocess.run(["desktop-file-validate", desktop], check=True)
    launcher = root / "asterism-launch"
    cli = root / "releases" / VERSION / "asterism"

    def control(command, success=True):
        run = subprocess.run([cli, command], env=env, timeout=20, text=True, capture_output=True)
        assert (run.returncode == 0) == success, (command, run.stdout, run.stderr)
        return run.stdout if success else run.stderr

    instance = root / ".instance"
    opened = home / "opened"
    model = root / "models/keep"
    model.parent.mkdir()
    model.write_text("weights")
    subprocess.run([launcher], env=env, check=True)
    try:
        url = wait(lambda: opened.read_text().splitlines()[0])
        assert url != f"http://127.0.0.1:{occupied}/"

        def api(path, body=None, error=0, headers=None):
            data = json.dumps(body).encode() if body is not None else None
            req = urllib.request.Request(url + path, data, headers or {"Content-Type": "application/json"})
            try:
                with urllib.request.urlopen(req, timeout=4) as resp:
                    assert not error
                    return json.load(resp)
            except urllib.error.HTTPError as ex:
                assert error == ex.code, (ex.code, ex.read())
                return None

        def post(action, version="", error=0, headers=None):
            return api("api/updates/" + action, {"version": version}, error, headers)

        initial = api("health")
        state = api("api/state")
        assert state["updates"]["managed"]
        data = Path(state["data"])
        (data / "keep").write_text("user data")
        tuning = {"temperature": .65, "min_p": .12, "top_p": .85, "top_k": 27}
        api("api/settings", tuning)

        def check_persistence():
            saved = api("api/state")["settings"]
            assert all(saved[k] == v for k, v in tuning.items())

        check_persistence()
        subprocess.run([cli, "launch"], env=env, check=True, timeout=10)
        wait(lambda: len(opened.read_text().splitlines()) == 2)
        assert opened.read_text().splitlines() == [url, url] and api("health") == initial
        post("stop", error=403, headers={"Content-Type": "text/plain"})
        post("stop", error=403, headers={"Origin": "http://example.org", "Content-Type": "application/json"})
        api("api/updates/stop", {"pid": initial["pid"] + 1}, error=409)
        marker = instance.read_text()
        try:
            instance.write_text("invalid\n")
            assert "Cannot verify" in control("stop", success=False)
            instance.write_text(f"{marker.split()[0]} {initial['pid'] + 1} {VERSION}\n")
            assert "Cannot verify" in control("restart", success=False)
            assert api("health") == initial
        finally:
            instance.write_text(marker)
        launcher.chmod(0o644)
        try:
            assert "launcher unavailable" in control("restart", success=False)
            assert api("health") == initial
        finally:
            launcher.chmod(0o755)
        post("apply", "../invalid", 409)
        (home / "VERSION").write_text("../invalid")
        post("check", error=409)
        new = "999998.0.0"
        package(new)
        assert post("check")["updates"]["available"]
        post("apply", "5.5.5", 409)
        with (home / ARCHIVE).open("ab") as archive:
            archive.write(b"corrupt")
        post("apply", new, 409)
        assert api("health") == initial
        package(new)
        post("apply", new)
        wait(lambda: instance.read_text().split()[-1] == new)
        assert api("health")["version"] == new
        assert api("api/state")["updates"]["previous"] == VERSION
        check_persistence()
        post("rollback", VERSION)
        wait(lambda: instance.read_text().split()[-1] == VERSION)
        assert api("health")["version"] == VERSION
        check_persistence()
        package("999999.0.0", broken=True)
        assert post("check")["updates"]["available"]
        post("apply", "999999.0.0")
        wait(lambda: (root / "failed").exists() and instance.exists())
        assert api("health")["version"] == VERSION
        assert api("api/state")["updates"]["failed"] == "999999.0.0"
        check_persistence()
        assert model.read_text() == "weights"
        assert (data / "keep").read_text() == "user data"
        assert (root / "current").read_text().strip() == VERSION
        # A normal stop followed by a launch must preserve the browser origin
        # even while the old server has TCP connections in TIME_WAIT.
        old = api("health")
        assert url in control("restart")
        assert api("health")["pid"] != old["pid"]
        assert opened.read_text().splitlines() == [url, url]
        check_persistence()
        control("stop")
        assert not instance.exists()
        assert "already stopped" in control("stop")
        env["ASTERISM_PORT"] = str(urllib.parse.urlsplit(url).port)
        assert url in control("restart")
        check_persistence()
        control("stop")
        subprocess.run([launcher], env=env, check=True)
        wait(lambda: len(opened.read_text().splitlines()) >= 3)
        assert opened.read_text().splitlines()[-1] == url
        check_persistence()
        print("Desktop installation, stop, restart, update, rollback and port reuse passed.")
    except Exception:
        print((root / "launcher.log").read_text()[-2500:])
        raise
    finally:
        if instance.exists():
            post("stop")
            wait(lambda: not instance.exists())


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temp, socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        sock.listen()
        test(Path(temp), sock.getsockname()[1])
