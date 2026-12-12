#!/usr/bin/env python3
"""Gold reference for the vision encoder: the official transformers code (qwen4_exp) in float32 on the official
weights, compared with what tests/test_vision wrote for the same picture.

    tests/test_vision models/qwen3.8-flash-next-vision.asterism.gguf PICTURE OUT
    tvenv/bin/python -I tests/ref_vision.py --src models/Qwen3.8-Flash-Next-FP8 --picture PICTURE --out OUT

It checks the resize (PNG only: the official processor's antialiased bicubic, as torch computes it) and then the
encoder on the picture as the engine resized it: the official patching, the ViT and the merger, token by token.
"""
import argparse
import json
import os
import struct
import zlib

import numpy as np
import torch

from transformers.models.qwen4_exp import modeling_qwen4_exp as M
from transformers.models.qwen4_exp.configuration_qwen4_exp import Qwen4ExpVisionConfig


def read_png(path):
    """8-bit RGB / RGBA PNG, not interlaced (enough for test pictures; transparency over white)."""
    b = open(path, "rb").read()
    assert b[:8] == b"\x89PNG\r\n\x1a\n"
    pos, idat, w = 8, b"", 0
    while pos < len(b):
        n, kind = struct.unpack(">I4s", b[pos:pos + 8])
        data = b[pos + 8:pos + 8 + n]
        if kind == b"IHDR":
            w, h, depth, ctype, _, _, inter = struct.unpack(">IIBBBBB", data)
            assert depth == 8 and ctype in (2, 6) and inter == 0, "unsupported PNG"
            ch = 3 if ctype == 2 else 4
        elif kind == b"IDAT":
            idat += data
        pos += 12 + n
    raw = zlib.decompress(idat)
    stride = w * ch
    out = np.zeros((h, stride), np.uint8)
    prev = np.zeros(stride, np.int32)
    for y in range(h):
        f, line = raw[y * (stride + 1)], np.frombuffer(raw, np.uint8, stride, y * (stride + 1) + 1).astype(np.int32)
        cur = np.zeros(stride, np.int32)
        for x in range(stride):
            a = cur[x - ch] if x >= ch else 0
            c = prev[x - ch] if x >= ch else 0
            if f == 0: v = line[x]
            elif f == 1: v = line[x] + a
            elif f == 2: v = line[x] + prev[x]
            elif f == 3: v = line[x] + (a + prev[x]) // 2
            else:
                p = a + prev[x] - c
                pa, pb, pc = abs(p - a), abs(p - prev[x]), abs(p - c)
                v = line[x] + (a if pa <= pb and pa <= pc else prev[x] if pb <= pc else c)
            cur[x] = v & 255
        out[y] = cur
        prev = cur
    img = out.reshape(h, w, ch).astype(np.float32)
    if ch == 4:
        al = img[..., 3:] / 255
        img = img[..., :3] * al + 255 * (1 - al)
    return np.round(img).astype(np.uint8)


def load_visual(src):
    idx = json.load(open(os.path.join(src, "model.safetensors.index.json")))["weight_map"]
    sd = {}
    hdrs = {}
    for name, f in idx.items():
        if not name.startswith("model.visual."):
            continue
        if f not in hdrs:
            with open(os.path.join(src, f), "rb") as fp:
                n = struct.unpack("<Q", fp.read(8))[0]
                hdrs[f] = (8 + n, json.loads(fp.read(n)))
        base, h = hdrs[f]
        t = h[name]
        a, b = t["data_offsets"]
        raw = np.fromfile(os.path.join(src, f), np.uint8, b - a, offset=base + a)
        assert t["dtype"] == "BF16"
        v = (raw.view(np.uint16).astype(np.uint32) << 16).view(np.float32).reshape(t["shape"])
        sd[name[len("model.visual."):]] = torch.from_numpy(v.copy())
    return sd


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", required=True)
    ap.add_argument("--picture", required=True)
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    rows, cols = map(int, open(os.path.join(a.out, "grid.txt")).read().split())
    H, W = rows * 32, cols * 32
    rgb = np.fromfile(os.path.join(a.out, "rgb.u8"), np.uint8).reshape(H, W, 3)
    if a.picture.lower().endswith(".png"):
        src = torch.from_numpy(read_png(a.picture)).permute(2, 0, 1)[None].float()
        ref = torch.nn.functional.interpolate(src, size=(H, W), mode="bicubic", antialias=True, align_corners=False)
        ref = ref.round().clamp(0, 255)[0].permute(1, 2, 0).numpy()
        d = np.abs(ref - rgb.astype(np.float32))
        print(f"resize {src.shape[3]}x{src.shape[2]} -> {W}x{H}: max |diff| {d.max():.0f}, mean {d.mean():.4f}, "
              f"pixels off by more than 1: {(d > 1).mean() * 100:.3f}%")

    cfg = json.load(open(os.path.join(a.src, "config.json")))["vision_config"]
    cfg["model_type"] = "qwen4_exp_vision"
    vc = Qwen4ExpVisionConfig(**cfg)
    vc._attn_implementation = "eager"
    model = M.Qwen4ExpVisionModel(vc).float().eval()
    missing, unexpected = model.load_state_dict(load_visual(a.src), strict=False)
    assert not unexpected, unexpected
    assert all("inv_freq" in m for m in missing), missing
    print("rope theta", model.rotary_pos_emb.config.rope_parameters, "inv_freq[:3]", model.rotary_pos_emb.inv_freq[:3].tolist())

    # the official patching (Qwen2VLImageProcessor.patchify) of the picture as the engine resized it
    x = torch.from_numpy(rgb).permute(2, 0, 1)[None].float() / 255
    x = (x - 0.5) / 0.5
    p = x.reshape(1, 3, rows, 2, 16, cols, 2, 16).permute(0, 2, 5, 3, 6, 1, 4, 7)
    p = p.unsqueeze(6).expand(-1, -1, -1, -1, -1, -1, 2, -1, -1).reshape(rows * cols * 4, 3 * 2 * 16 * 16)
    grid = torch.tensor([[1, rows * 2, cols * 2]])
    with torch.no_grad():
        ref = model(p, grid_thw=grid).pooler_output.numpy()
    got = np.fromfile(os.path.join(a.out, "emb.f32"), np.float32).reshape(ref.shape)
    cos = (ref * got).sum(1) / (np.linalg.norm(ref, axis=1) * np.linalg.norm(got, axis=1))
    rel = np.linalg.norm(ref - got) / np.linalg.norm(ref)
    print(f"{ref.shape[0]} tokens: cosine min {cos.min():.6f} mean {cos.mean():.6f}, relative error {rel:.5f}, "
          f"max |diff| {np.abs(ref - got).max():.4f} (values up to {np.abs(ref).max():.2f})")


if __name__ == "__main__":
    main()
