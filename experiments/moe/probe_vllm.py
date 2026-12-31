"""Attempt local CPU generation with upstream vLLM. Set a memory limit outside this process."""
import argparse
import os
from pathlib import Path

os.environ.setdefault("VLLM_HOST_IP", "127.0.0.1")
os.environ.setdefault("VLLM_CPU_KVCACHE_SPACE", "1")
os.environ.setdefault("HF_HUB_OFFLINE", "1")
os.environ.setdefault("VLLM_NO_USAGE_STATS", "1")


def main():
    from vllm import LLM, SamplingParams

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("model", choices=["nc", "q4"])
    parser.add_argument("--no-uva", action="store_true")
    args = parser.parse_args()
    opts = {}
    if args.model == "nc":
        opts.update(config_format="mistral", load_format="mistral", tokenizer_mode="mistral")
    elif args.no_uva:
        opts["engram_config"] = {"cpu_offload": False}
    llm = LLM(model=str(Path("models", args.model).resolve(strict=True)), max_model_len=4096,
              max_num_seqs=1, enforce_eager=True, language_model_only=True, **opts)
    result = llm.chat([dict(role="user", content="Quanto fa 17 per 23? Rispondi solo con il numero.")],
                      SamplingParams(temperature=0, max_tokens=96), chat_template_kwargs={"reasoning_effort": "low"})
    print("Generated", len(result[0].outputs[0].token_ids), "tokens")


if __name__ == "__main__":
    main()
