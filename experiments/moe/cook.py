#!/usr/bin/env python3
"""Build a reference, evaluate it, release the temporary disk space, then test the CPU recipe."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
os.chdir(ROOT)
DATA = Path("models/moe-eval")
DATA.mkdir(exist_ok=True)
CATALOG = json.loads(Path("models.json").read_text())
NANO = "nemochonk-nano-95b-a7b-preview"
QWEN = "qwen4-35b-a3b"
THREADS = "10"


def run(*cmd, **env):
    print(time.ctime(), *cmd, flush=True)
    subprocess.run(cmd, check=True, env={**os.environ, "OMP_NUM_THREADS": "4", **env})


def check_disk(gb, wait=0):
    # Some filesystems (notably Btrfs) return the reference space gradually.
    deadline = time.monotonic() + wait
    while shutil.disk_usage(DATA).free < gb * 10**9:
        if time.monotonic() >= deadline:
            raise RuntimeError(f"Need {gb} GB of free space before this stage")
        time.sleep(5)


def model_path(engine, name):
    return Path("models") / next(iter(CATALOG[engine][name]["files"]))


def holdout():
    lines = Path("experiments/four/quality.tsv").read_text().splitlines()
    return "\n\n".join("\n".join(row.split("\t")[3:]) for row in lines)


def tokens(text, name, limit):
    out = subprocess.check_output(["tests/test_tokenizer", "models/q4/tokenizer.json", "special"],
                                  input=(text + "\0").encode())
    ids = list(map(int, out.split()))[:limit]
    path = DATA / name
    path.write_text(",".join(map(str, ids)))
    return "@" + str(path), ids


def compare(reference, candidate, ids):
    shape = len(ids), 248320
    a, b = [np.memmap(path, dtype="<f4", mode="r", shape=shape) for path in (reference, candidate)]
    kl, agree, ce = [], [], []
    for i, nxt in enumerate(ids[1:]):
        x = np.stack((a[i], b[i])).astype(np.float64)
        x -= x.max(axis=1, keepdims=True)
        x -= np.log(np.exp(x).sum(axis=1, keepdims=True))
        if not np.isfinite(x).all():
            raise ValueError(f"nonfinite logits at {i}")
        kl.append((np.exp(x[0]) * (x[0] - x[1])).sum())
        agree.append(x[0].argmax() == x[1].argmax())
        ce.append(-x[:, nxt])
    ppl = np.exp(np.mean(ce, axis=0))
    result = dict(positions=len(kl), kl=float(np.mean(kl)), top1=float(np.mean(agree)),
                  ppl_ref=float(ppl[0]), ppl=float(ppl[1]), relative_ppl=float(ppl[1]/ppl[0]-1))
    print(result, flush=True)
    candidate.with_suffix(".json").write_text(json.dumps(result, indent=2) + "\n")


def qwen(stage):
    target = model_path("asterism-inferenz", QWEN)
    calib = DATA / "q4.imx"
    base = DATA / "q4-ref.f32"
    test, ids = tokens(holdout(), "holdout.ids", 768)
    convert = ["./asterism-qwen4", "convert", "--src", "models/q4", "-t", THREADS,
               "--head", "F16", "--embed", "F16"]
    dump = ["./asterism", "dump", "-c", "4096", "-t", THREADS, "--hotlist", "off", "--state-dir", "off"]
    if stage in ("all", "reference"):
        check_disk(72)
        prompts = Path("experiments/verify/scout.tsv").read_text().splitlines()
        text = "".join("<|im_start|>user\n" + row.split("\t")[3] + "<|im_end|>\n<|im_start|>assistant\n<think></think>"
                       for row in prompts)
        text += Path("docs/ARCHITECTURE.md").read_text() + "\n" + Path("src/chat.c").read_text()
        train, _ = tokens(text, "calibration.ids", 3072)
        with tempfile.TemporaryDirectory(dir=DATA) as d:
            ref = Path(d) / "reference.gguf"
            run(*convert, "--out", ref)
            run(*dump, "-m", ref, "--tokens", train, "--last", "1", "--out", "/dev/null",
                "--exact-head", ASTERISM_IMATRIX=str(calib))
            run(*dump, "-m", ref, "--tokens", test, "--out", base, "--exact-head")
    if stage in ("all", "candidate"):
        check_disk(52, wait=180)
        if target.exists():
            raise FileExistsError(target)
        with tempfile.TemporaryDirectory(dir=DATA) as d:
            partial = Path(d) / target.name
            run(*convert, "--out", partial, "--imatrix", calib, "--experts", "Q4L", "--dense", "Q8G",
                "--hc", "Q8G", "--shared", "Q8G", "--ple", "Q8G", "--router", "F16", "--screen", "Q4L")
            run("./asterism", "info", "-m", partial)
            shutil.copyfile("models/q4/LICENSE", target.with_suffix(".LICENSE"))
            partial.rename(target)
    if stage in ("all", "evaluate"):
        for kind, flags in (("exact", ["--exact-head"]), ("screen", [])):
            candidate = DATA / f"q4-{kind}.f32"
            run(*dump, "-m", target, "--tokens", test, "--out", candidate, *flags)
            compare(base, candidate, ids)


def nano(stage):
    target = model_path("asterism-inferenz", NANO)
    corpus = DATA / "holdout.txt"
    corpus.write_text(holdout())
    base = DATA / "nano-ref.logits"
    ppl = ["build/llama-cpu/bin/llama-perplexity", "-t", THREADS, "-ngl", "0", "--no-repack",
           "-c", "256", "-b", "256", "-ub", "128", "-f", corpus, "--chunks", "5",
           "--kl-divergence-base", base]
    if stage in ("all", "reference"):
        check_disk(70)
        with tempfile.TemporaryDirectory(dir=DATA) as d:
            ref = Path(d) / "reference.gguf"
            run(sys.executable, "build/llama-src/convert_hf_to_gguf.py", "models/nc",
                "--mistral-format", "--outtype", "f16", "--outfile", ref,
                PYTHONPATH=str(ROOT / "build/nemo-python"))
            run(*ppl, "-m", ref, ASTERISM_GDP_REFERENCE="1")
    if stage in ("all", "candidate"):
        check_disk(60, wait=180)
        run(sys.executable, "tools/convert_nemochonk.py", "--src", "models/nc", "--out", target)
    if stage in ("all", "evaluate"):
        run(*ppl, "-m", target, "--kl-divergence")
        run(sys.executable, "experiments/moe/nano_eval.py", "--model", target, "--check-state")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("model", choices=("q4", "nc"))
    parser.add_argument("stage", nargs="?", choices=("all", "reference", "candidate", "evaluate"), default="all")
    args = parser.parse_args()
    (qwen if args.model == "q4" else nano)(args.stage)
