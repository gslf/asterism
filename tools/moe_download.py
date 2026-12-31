#!/usr/bin/env python3
"""Resume pinned official source shards and verify their Hub object hashes."""
import argparse
import concurrent.futures
import hashlib
import json
from pathlib import Path
import subprocess
import time

SOURCES = {
    "q4": ("Qwen/Qwen4-35B-A3B-FP8", "96ea0a8503cae69ab63ba4710bce595e50d2998e",
           {"config.json", "model.safetensors.index.json", "tokenizer-compat/tokenizer.json",
            "tokenizer-compat/chat_template.jinja", "LICENSE", "README.md"}),
    "nc": ("mistralai/NemoChonk-Nano-95B-A7B-Preview", "001e8a39c5a0559a4da5683056bcc5547f0a2a18",
           {"params.json", "consolidated.safetensors.index.json", "tekken.json", "LICENSE.md", "README.md"}),
}


def verify(path, item):
    if path.stat().st_size != item["size"]:
        raise ValueError(f"Unexpected size for {path}")
    if "lfs" in item:
        h = hashlib.sha256()
        expected = item["lfs"]["sha256"]
    else:
        h = hashlib.sha1(f"blob {item['size']}\0".encode())
        expected = item["blobId"]
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(4 << 20), b""):
            h.update(chunk)
    if h.hexdigest() != expected:
        raise ValueError(f"Hash mismatch for {path}")


def download(name, args):
    repo, rev, files = SOURCES[name]
    folder = Path("models") / name
    folder.mkdir(parents=True, exist_ok=True)
    curl = ["curl", "-q", "--proto", "=https", "-fsSL", "--connect-timeout", "25",
            "--speed-limit", "10000", "--speed-time", "90"]
    if args.interface:
        curl += ["--interface", "if!" + args.interface]
    meta = folder / "meta.json"
    if not meta.exists():
        url = f"https://huggingface.co/api/models/{repo}/revision/{rev}?blobs=true"
        data = subprocess.check_output(curl + ["--retry", "5", url])
        json.loads(data)
        meta.write_bytes(data)
    m = json.loads(meta.read_bytes())
    if (m["id"], m["sha"]) != (repo, rev):
        raise ValueError(f"Wrong revision in {meta}")
    items = {f["rfilename"]: f for f in m["siblings"]}
    shards = sorted((k for k in items if k.endswith(".safetensors")), reverse=True)
    if not shards or any('/' in k or not k.startswith(("model-", "consolidated-")) for k in shards):
        raise ValueError("Unexpected shard names")

    def get(key):
        item = items[key]
        path = folder / Path(key).name
        if path.exists():
            verify(path, item)
            return
        part = path.with_name(path.name + ".part")
        url = f"https://huggingface.co/{repo}/resolve/{rev}/{key}"
        for attempt in range(10):
            if part.exists() and part.stat().st_size >= item["size"]:
                break
            result = subprocess.run(curl + ["-C", "-", "-o", str(part), "-w",
                                    f"{path} %{{local_ip}} %{{speed_download}} B/s %{{http_code}}\n", url])
            if not result.returncode:
                break
            time.sleep(min(60, 2**attempt))
        verify(part, item)
        part.rename(path)
        print(time.ctime(), "verified", path, flush=True)

    with concurrent.futures.ThreadPoolExecutor(args.workers) as pool:
        list(pool.map(get, sorted(files) + shards))
    print(time.ctime(), "complete", name, flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--interface", help="bind transfers exclusively to this network interface")
    parser.add_argument("--workers", type=int, default=5)
    parser.add_argument("--model", choices=SOURCES)
    options = parser.parse_args()
    for model in [options.model] if options.model else SOURCES:
        download(model, options)
