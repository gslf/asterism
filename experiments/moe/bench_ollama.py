"""Private offline Ollama comparison on the same weights. Ollama adds BOS in raw mode."""
import argparse
import csv
import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import time
from urllib.request import Request, urlopen

from prompts import prompts

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--binary", default="build/compare/bin/ollama")
parser.add_argument("--threads", type=int, default=10)
args = parser.parse_args()
out = Path("models/moe-eval")
digest = "e47279db92e536920d1210e999f3c51bc20e24c412d8abd57209399640e89578"
model = Path("models/nemochonk-nano-95b-a7b-preview-mxfp4-q8.gguf").resolve(strict=True)
with socket.socket() as sock:
    sock.bind(("127.0.0.1", 0))
    addr = "127.0.0.1:" + str(sock.getsockname()[1])


def api(route, **body):
    data = json.dumps(dict(model="nano", stream=False, **body)).encode() if body else None
    with urlopen(Request(f"http://{addr}/api/{route}", data), timeout=600) as r:
        return json.load(r)


with tempfile.TemporaryDirectory(dir=out) as home, (out/"ollama.log").open("w") as log:
    store = Path(home).absolute() / "models"
    (store/"blobs").mkdir(parents=True)
    (store/"blobs"/f"sha256-{digest}").symlink_to(model)
    env = dict(os.environ, HOME=str(store.parent), OLLAMA_HOST=addr, OLLAMA_MODELS=str(store),
               OLLAMA_NOPRUNE="1", OLLAMA_NO_CLOUD="1", OLLAMA_NUM_PARALLEL="1")
    with subprocess.Popen([args.binary, "serve"], env=env, stderr=log, stdout=log) as proc:
        try:
            for i in range(60):
                try:
                    print(api("version"), flush=True)
                    break
                except OSError:
                    time.sleep(1)
            else:
                raise RuntimeError("Ollama not ready")
            api("create", files={"model.gguf": "sha256:"+digest})
            with (out/"ollama.csv").open("w") as f:
                rows = csv.writer(f, lineterminator="\n")
                rows.writerow(["prompt", "prompt_tokens", "tokens", "seconds", "decode_tps"])
                for i, prompt in enumerate(["Count to ten.", *prompts], -1):
                    raw = '[MODEL_SETTINGS]{"reasoning_effort": "low"}[/MODEL_SETTINGS][INST]' + prompt + '[/INST]'
                    r = api("generate", raw=True, prompt=raw, options=dict(num_gpu=0, num_thread=args.threads,
                            num_ctx=4096, num_predict=96 if i >= 0 else 8, temperature=0, repeat_penalty=1))
                    sec = r["eval_duration"]/1e9
                    row = [i, r["prompt_eval_count"], r["eval_count"], sec, round(r["eval_count"]/sec, 3)]
                    print(row, flush=True)
                    rows.writerow(row)
                    f.flush()
        finally:
            proc.terminate()
            proc.wait(timeout=45)
