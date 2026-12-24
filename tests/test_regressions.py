#!/usr/bin/env python3
"""Model-free checks of sampling, head selection, cache limits and reply formats."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    failed = total = 0

    def check(name, got, want):
        nonlocal failed, total
        total += 1
        ok = got == want
        failed += not ok
        print(f"{'PASS' if ok else 'FAIL'} {name}: {got!r}; expected {want!r}")

    with tempfile.TemporaryDirectory(prefix="asterism-tests-") as td:
        d = Path(td)

        def build(name, dependencies, *modules):
            sources = [ROOT / "src" / f for f in dependencies]
            for module in modules:
                sources.extend(sorted((ROOT / "src" / module).glob("*.c")))
            c = ROOT / "tests" / "regressions" / f"{name}.c"
            exe = d / name
            cmd = shlex.split(os.environ.get("CC", "cc")) + [
                "-O2", "-march=native", "-std=gnu23", "-fopenmp",
                "-ffunction-sections", "-fdata-sections", "-I", str(ROOT / "src"),
                str(c), *sources,
                "-Wl,--gc-sections", "-lm", "-lpthread", "-luring", "-ldl", "-o", str(exe),
            ]
            subprocess.run(cmd, check=True)
            return exe

        s = build("sampler", ["sampler.c"])
        out = subprocess.run([s], check=True, capture_output=True, text=True, timeout=10)
        values = dict(line.split() for line in out.stdout.splitlines())
        check("top_k=0 preserves full support", int(values["support"]), 10000)
        check("top_k=1 keeps global maximum", int(values["winner"]), 9999)
        check("repeat penalty applies once per token ID", float(values["repeat_logit"]), 2.0)

        h = build("head", ["forward/head.c", "gpu.c", "quant.c", "quant_vnni.c",
                           "threadpool.c", "util.c", "sampler.c"], "quant", "gpu", "threadpool")
        try:
            subprocess.run([h], check=True, capture_output=True, text=True, timeout=3)
        except subprocess.TimeoutExpired:
            check("head candidate selection terminates", "timeout", "returned")
        else:
            check("head candidate selection terminates", "returned", "returned")

        stream = ["server/stream.c", "server/events.c", "server/routes.c",
                  "tokenizer.c", "chat.c", "json.c", "util.c"]
        s = build("stop", stream, "chat", "tokenizer")
        out = subprocess.run([s], check=True, capture_output=True, text=True, timeout=10)
        values = dict(line.split(" ", 1) for line in out.stdout.splitlines())
        for i, name in enumerate(["completion stream", "chat stream", "chat non-stream"]):
            check(f"split stop string: {name}", values[f"case{i}"], "[hello ]")

        s = build("tools", stream, "chat", "tokenizer")
        out = subprocess.run([s], check=True, capture_output=True, text=True, timeout=10)
        values = dict(line.split(" ", 1) for line in out.stdout.splitlines())
        check("streamed tool call: pieces join to the finished call", values["joined"], "same")
        check("streamed tool call: visible while it is written", values["early"], "yes")
        check("streamed tool call: name", values["name"], "write")

        reply = build("reply", ["server/reply.c", "server/events.c", "server/prompt.c", "json.c"])
        subprocess.run([reply], check=True, timeout=10)
        check("OpenAI and Anthropic reply formats", True, True)

        c = build("cache", ["expert_cache.c", "util.c"], "cache")
        subprocess.run([c], check=True, capture_output=True, text=True, timeout=10)
        check("cache respects insufficient budget", True, True)

    print(f"\n{failed}/{total} regressions detected")
    return int(failed > 0)

if __name__ == "__main__":
    raise SystemExit(main())
