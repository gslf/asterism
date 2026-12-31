"""Partial-cache A/B/C comparison for Qwen4, greedy single-token decoding."""
import csv
import json
from pathlib import Path
import re
import subprocess
import sys

prompts = [
    "Scrivi una funzione Python che calcoli il massimo comune divisore con l'algoritmo di Euclide.",
    "Explain how TCP handles out-of-order packets, with an example.",
    "Scrivi una storia di due pagine su una bibliotecaria che trova un manoscritto del Trecento.",
]
writer = csv.writer(sys.stdout, lineterminator="\n")
writer.writerow(["prompt", "lookahead", "tokens_s", "bytes_read", "stall_s"])
for i, prompt in enumerate(prompts):
    ref = None
    for j in range(3):
        mode = (j+i) % 3
        r = subprocess.run(["./asterism", "bench", "-m", "qwen4-35b-a3b", "-c", "4096", "--effort", "off",
                            "--hotlist", "off", "--state-dir", "off", "--no-spec", "--cache", "4G",
                            "-p", prompt, "-n", "80", "--lookahead", str(mode)], capture_output=True, check=True)
        Path(f"models/moe-eval/ssd-{i}-{mode}.log").write_bytes(r.stderr + r.stdout)
        output = r.stdout.decode()
        text = output.split("\n\x1b[2m[")[0]
        if ref is None:
            ref = text
        assert text == ref
        cache = json.loads(output.splitlines()[-1])["cache"]
        tg = re.search(r"generated @ ([.\d]+) tok/s", output).group(1)
        writer.writerow([i, mode, tg, cache["bytes_read"], cache["stall_s"]])
        sys.stdout.flush()
