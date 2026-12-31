"""Score native Nano against the holdout produced by llama-perplexity --kl-divergence-base."""
import argparse
import json
from pathlib import Path
import struct
import subprocess
import tempfile

import numpy as np

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--chunks", type=int, default=5)
parser.add_argument("--check-state", action="store_true")
parser.add_argument("--model", default="models/nemochonk-nano-95b-a7b-preview-mxfp4-q8.gguf")
args = parser.parse_args()
base = Path("models/moe-eval")
scores = []
with (base / "nano-ref.logits").open("rb") as f, tempfile.TemporaryDirectory(dir=base) as tmp:
    tag, ctx, vocab, chunks = struct.unpack("<8siii", f.read(20))
    assert tag == b"_logits_" and ctx == 256 and vocab == 262144
    tokens = np.fromfile(f, "<i4", chunks * ctx).reshape(chunks, ctx)
    out = Path(tmp) / "native.f32"

    def run(ids, last, *flags):
        cmd = ["./asterism", "dump", "-m", args.model, "-c", str(ctx),
               "--tokens", ",".join(map(str, ids)), "--last", str(last), "--out", str(out), *flags]
        subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL)
        return np.fromfile(out, "<f4").reshape(last, vocab)

    if args.check_state:
        seq = tokens[0, :12]
        simple = run(seq, 12, "--stepwise")
        for flags in [(), ("--snaptest",)]:
            other = run(seq, 12, *flags)
            print(flags, "max absolute difference", np.max(abs(simple-other)), flush=True)
            np.testing.assert_array_equal(simple, other)
    rows = ctx - ctx//2 - 1
    for i, ids in enumerate(tokens[:args.chunks]):
        ids[0] = 1  # prepend BOS at each window, as in the reference evaluator
        raw = np.fromfile(f, "<u2", rows*(vocab+4)).reshape(rows, vocab+4)
        scale, offset = raw[:, :4].copy().view("<f4").astype(float).T
        logits = run(ids[:-1], rows)
        for j, row in enumerate(logits):
            ref = raw[j, 4:] * scale[j] + offset[j]
            # The reference clips the tail and scores only log probabilities above -16.
            keep = ref > -16.0
            logp = row.astype(float)
            logp -= logp.max()
            logp -= np.log(np.exp(logp).sum())
            target = ids[ctx//2+1+j]
            scores.append((-ref[target], -logp[target], (np.exp(ref[keep])*(ref[keep]-logp[keep])).sum(), ref.argmax()==row.argmax()))
        a, b, kl, match = np.mean(scores, axis=0)
        print(json.dumps(dict(positions=len(scores), reference_ppl=np.exp(a), native_ppl=np.exp(b),
                              kl_nats_truncated=kl, top1_agreement=match)), flush=True)
