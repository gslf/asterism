"""Measure throughput and MTP acceptance for real requests on a private Nano worker."""
import argparse
import json
from pathlib import Path
import socket
import subprocess
import time
from urllib.request import Request, urlopen

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--threads", type=int, default=10)
parser.add_argument("--draft", type=int, default=0)
parser.add_argument("--tag", default="")
parser.add_argument("--tokens", type=int, default=96)
args = parser.parse_args()
out = Path("models/moe-eval")
out.mkdir(exist_ok=True)
prefix = out / f"nano-t{args.threads}-k{args.draft}{args.tag}"
with socket.socket() as sock:
    sock.bind(("127.0.0.1", 0))
    port = str(sock.getsockname()[1])

cmd = ["build/llama-cpu/bin/llama-server", "-m", "models/nemochonk-nano-95b-a7b-preview-mxfp4-q8.gguf",
       "--host", "127.0.0.1", "--port", port, "--alias", "nano", "--no-repack", "-ngl", "0",
       "-np", "1", "-c", "32768", "-t", str(args.threads), "--no-webui", "--jinja"]
if args.draft:
    cmd.extend(["--spec-type", "draft-mtp", "--spec-draft-n-max", str(args.draft), "--spec-draft-ngl", "0"])


def api(path, body=None):
    data = json.dumps(body).encode() if body else None
    req = Request(f"http://127.0.0.1:{port}/{path}", data, {"Content-Type": "application/json"})
    with urlopen(req, timeout=600) as r:
        return json.load(r)


with prefix.with_suffix(".log").open("w") as log, subprocess.Popen(cmd, stdout=log, stderr=log) as proc:
    try:
        until = time.monotonic() + 600
        while proc.poll() is None and time.monotonic() < until:
            try:
                if api("health").get("status") == "ok":
                    break
            except OSError:
                pass
            time.sleep(1)
        else:
            raise RuntimeError(f"server not ready, see {log.name}")
        with prefix.with_suffix(".jsonl").open("w") as results:
            for i, prompt in enumerate([
                "Count to ten.",
                "Spiega il ciclo dell'acqua in cinque passaggi, con esempi di evaporazione e condensazione.",
                "Write a Python function that merges two sorted lists. Explain the time and space complexity.",
                "Ho 18 scatole con 24 matite ciascuna. Le distribuisco a 16 classi in parti uguali. Mostra il calcolo e la verifica.",
            ]):
                r = api("v1/chat/completions", dict(model="nano", temperature=0, reasoning_effort="low",
                        max_tokens=args.tokens if i else 16, messages=[dict(role="user", content=prompt)]))
                print(json.dumps(r), file=results, flush=True)
                print(i, r.get("timings"), flush=True)
    finally:
        proc.terminate()
        proc.wait(timeout=45)
