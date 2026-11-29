"""While a turn runs the terminal shows the plan, each call and what happens now."""
import subprocess
import sys

result = subprocess.run([sys.argv[1], "--frame-dump-live"], capture_output=True,
                        text=True, encoding="utf-8", check=True, timeout=10)
out = result.stdout
assert "think · A small game. I will plan it first." in out, out
assert "plan · 1 of 4 done" in out, out            # the plan stays above the input
assert "✓ 1. Write the skeleton" in out, out
assert "› 2. Add input handling" in out, out
assert "tool · fs.write path=game.c content=(2.1 kB)" in out, out
assert "ok: {bytes_written: 2104}" in out, out
assert "writing fs_write (88 bytes)" in out, out   # a call while it is written
assert "return getchar();" in out, out             # its content, escapes undone
assert "asterism_plan" not in out, out             # replaced by the plan itself
assert "step 2/4 · writing fs_write" in out, out   # status line
