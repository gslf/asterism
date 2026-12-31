#!/usr/bin/env python3
"""Asterism CPU recipe for the official packed NemoChonk Nano checkpoint."""
import argparse
import logging
from pathlib import Path
import shutil
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "build/llama-src"), str(ROOT / "build/nemo-python")]
import torch
from conversion.nemochonk import NemoChonkModel, gguf


class AsterismNano(NemoChonkModel):
    model_arch = gguf.MODEL_ARCH.NEMOCHONK

    # The upstream loader repacks routed experts directly, byte for byte.
    # Preserve the small recurrent controls and both sides of the latent
    # bottleneck, through which all ten routed outputs share a projection.
    def tensor_force_quant(self, name, new_name, bid, n_dims):
        if new_name.endswith((".ssm_alpha.weight", ".ssm_beta.weight", ".indexer.attn_q_b.weight",
                              ".indexer.attn_k.weight", ".ffn_latent_down.weight",
                              ".ffn_latent_up.weight")) or new_name == "token_embd.weight":
            return gguf.GGMLQuantizationType.F16
        return super().tensor_force_quant(name, new_name, bid, n_dims)

    def set_gguf_parameters(self):
        super().set_gguf_parameters()
        hp = self.hparams
        moe = hp["moe"]
        if (hp["dim"], hp["n_layers"], moe["num_experts"], moe["num_experts_per_tok"],
            moe["expert_latent_dim"], moe["expert_hidden_dim"]) != (3072, 72, 512, 10, 768, 4096):
            raise ValueError("Expected NemoChonk Nano 95B A7B Preview")
        self.gguf_writer.add_string("asterism.recipe", "MXFP4 routed, F32 routers, F16 latent/GDP controls/index QK/embedding, Q8_0 dense and output")
        self.gguf_writer.add_string("asterism.source_revision", "001e8a39c5a0559a4da5683056bcc5547f0a2a18")
        self.gguf_writer.add_string("asterism.license_notice", (self.dir_model / "LICENSE.md").read_text())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--src", type=Path, default=ROOT / "models/nc")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--dry-run", action="store_true")
    args = parser.parse_args()
    logging.basicConfig(level=logging.INFO)
    if args.out.exists():
        parser.error("output already exists")
    if not args.dry_run and shutil.disk_usage(args.out.parent).free < 60_000_000_000:
        parser.error("need 60 GB free to convert Nano")
    part = args.out.with_suffix(".partial.gguf")
    with torch.inference_mode():
        model = AsterismNano(args.src, gguf.LlamaFileType.MOSTLY_Q8_0, part,
                             model_name="NemoChonk Nano 95B A7B Preview Asterism", dry_run=args.dry_run)
        model.write()
    if not args.dry_run:
        if model.fname_out != part or part.stat().st_size < 55_000_000_000:
            raise RuntimeError("unexpected GGUF output")
        shutil.copyfile(args.src / "LICENSE.md", args.out.with_suffix(".LICENSE.md"))
        part.rename(args.out)


if __name__ == "__main__":
    main()
