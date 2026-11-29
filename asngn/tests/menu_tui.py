"""The menu, the sessions sidebar, the settings, a form and the inspector, as they are drawn."""
import subprocess
import sys


def frame(flag):
    return subprocess.run([sys.argv[1], flag], capture_output=True, text=True,
                          encoding="utf-8", check=True, timeout=10).stdout


out = frame("--frame-dump-menu")
for group in ("SESSION", "PROJECT", "ANSWER", "ASTERISM"):
    assert group in out, out
assert "▸ n  New session" in out, out                # the cursor starts on the first entry
assert "p  New project…" in out, out
assert "b  Sessions sidebar       C-b" in out, out   # the key that does it without the menu
assert ",  Settings…" in out, out
assert "a  Ask memory…" in out and "f  Forget cached answers…" in out, out
assert "A new session in project site, working in its folder." in out, out
assert "site/fix-login" in out, out                  # header: project/session

out = frame("--frame-dump-sessions")
lines = out.splitlines()
order = [next(i for i, line in enumerate(lines) if text in line)
         for text in ("CHATS", "main", "PROJECTS", "▾ site", "● fix-login", "▸ game")]
assert order == sorted(order), out                   # chats, then each project with its sessions
assert "Enter open · d delete" in out, out           # what the keys do on the row under the cursor
assert "n session · p project" in out, out

out = frame("--frame-dump-settings")
for text in ("THIS SESSION", "THIS RUN", "SCREEN, REMEMBERED", "▸ Mode", "< coding >",
             "Before it acts          ask me", "Left Right change"):
    assert text in out, out

out = frame("--frame-dump-form")
for text in ("new project", "A project is a folder.", "▸ Name", "Folder",
             "Enter create · Tab next field · Esc cancel"):
    assert text in out, out

out = frame("--frame-dump")
assert "Ctrl+X opens the menu" in out, out
assert "C-x menu · F1 keys" in out, out

# The inspector: three views, short labels.
VIEWS = {
    "stats": ("SESSION", "turns                   12", "tok in               48.2k", "budget                 27%",
              "RUN", "cache miss              12", "ALL SESSIONS", "tok today           120.0k"),
    "info": ("MODELS", "● main qwen3-14b-q4.gguf", "router planner generator", "CONFIG",
             "mode                coding", "confirm             ask me", "folder      /srv/code/site"),
    "monitor": ("TOOLS", "on                     5/7", "✓ fs.read             12ms",
                "✗ shell.run           2.4s", "MEMORY", "about you               12", "curated"),
}
for view, texts in VIEWS.items():
    out = frame("--frame-dump-pane-" + view)
    assert "stats info monitor" in out, out   # every view is named in the title
    for text in texts:
        assert text in out, (view, text, out)
