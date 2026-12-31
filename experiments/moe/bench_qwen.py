"""Interleaved A/B. Each run starts a new worker. Decode speed excludes loading and prompt processing."""
import argparse
import csv
import json
import os
from pathlib import Path
import re
import subprocess
import time

from prompts import prompts

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--effort", default="off", choices=["off", "low", "high", "xhigh"])
parser.add_argument("--tokens", default=80, type=int)
parser.add_argument("--threads", type=int)
parser.add_argument("--spec-k", type=int, choices=[1,2,3])
parser.add_argument("--auto-only", action="store_true")
parser.add_argument("--model", default="qwen4-35b-a3b", choices=["nemochonk-nano-95b-a7b-preview", "qwen4-35b-a3b"])
args = parser.parse_args()
nano = args.model.startswith("nemo")
out = Path("models/moe-eval")
out.mkdir(exist_ok=True)
variants = {"exact": ["--exact-head", "--no-spec"], "screen": ["--no-spec"], "auto": [],
            "k1": ["--spec-k", "1"], "pread": ["--no-spec"]}
if nano:
    variants = {"no-spec": ["--no-spec"], "k1": ["--spec-k", "1"], "k2": ["--spec-k", "2"], "k3": ["--spec-k", "3"], "full-draft": ["--exact-head"]}
if args.auto_only:
    variants = {"auto": []}
if args.spec_k:
    variants = {f"k{args.spec_k}": ["--spec-k", str(args.spec_k)]}
tag = f"-{args.effort}-{args.tokens}" if args.auto_only or args.effort != "off" else ""
if args.threads:
    tag += f"-t{args.threads}"
if args.spec_k:
    tag += f"-k{args.spec_k}"
prefix = "nano" if nano else "q4"
with (out / f"{prefix}-bench{tag}.csv").open("w") as f:
    rows = csv.writer(f, lineterminator="\n")
    rows.writerow(["prompt", "variant", "pp", "tokens", "tg", "ttft", "spec", "wall"])
    for i, prompt in enumerate(prompts):
        names = list(variants)
        for name in names[i:] + names[:i]:
            env = dict(os.environ)
            if name == "pread":
                env["ASTERISM_HEAD_PREAD"] = "1"
            cmd = ["./asterism", "bench", "-m", args.model, "-c", "4096", "--effort", args.effort,
                    "--hotlist", "off", "--state-dir", "off", "-p", prompt, "-n", str(args.tokens), *variants[name]]
            if args.threads:
                cmd.extend(["-t", str(args.threads)])
            start = time.monotonic()
            r = subprocess.run(cmd, capture_output=True, env=env)
            (out / f"{prefix}-{i}-{name}{tag}.log").write_bytes(r.stderr + r.stdout)
            r.check_returncode()
            s = r.stdout.decode(errors="replace")
            data = re.search(r"cached\) @ ([.\d]+) tok/s, (\d+) generated @ ([.\d]+) tok/s, ttft ([.\d]+)s([^\]]*)", s)
            if not data:
                raise RuntimeError(f"No timing data for {i}-{name}")
            row = [i, name, *data.groups(), round(time.monotonic()-start, 3)]
            print(row, flush=True)
            rows.writerow(row)
            f.flush()
            json.loads(s.splitlines()[-1])
