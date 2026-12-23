"""Run with python3 tests/explore_e2e.py /path/to/qwen3.8-flash-next.asterism.gguf."""
import argparse
from pathlib import Path
import tempfile
import time

from test_models import INTERNAL, ROOT, api, serve


def check(url):
    percentages = []
    for _ in range(500):
        state = api(url, "/api/state", timeout=60)
        r = state["readiness"]
        if "weights_percent" in r:
            assert r["model_state"] == "loading" and 0 <= r["weights_percent"] < 100
            percentages.append(r["weights_percent"])
        if not state["downloading"]:
            break
        time.sleep(.2)
    assert state["engine"] and not state["downloading"], state["download_status"]
    assert percentages == sorted(percentages)
    r = api(url, "/api/readiness")
    assert r["engine_state"] == r["model_state"] == "ready" and "weights_percent" not in r
    body = dict(engine=INTERNAL, model=state["model_id"], tokens=[],
                prompt="How many hours are there in two days?", temperature=1, min_p=0)

    def step(**changes):
        result = api(url, "/api/explore", dict(body, **changes), timeout=120)
        assert 0 < result["entropy_bits"] < 18
        assert 0 <= result["cached_tokens"] < result["context"] <= result["context_limit"] == 4096
        assert len(result["routing"]) == 48 and result["experts_per_layer"] == 512
        for layer in result["routing"]:
            assert len(layer["ids"]) == len(set(layer["ids"])) == len(layer["weights"]) == 10
            assert all(0 <= i < 512 for i in layer["ids"])
            assert all(0 <= w <= 1 for w in layer["weights"])
            assert abs(sum(layer["weights"]) - 1) < 1e-5 and 0 < layer["mass"] <= 1.00001
        return result

    raw = step()
    off = step(reasoning=False)
    on = step(reasoning=True)
    assert (raw["phase"], off["phase"], on["phase"]) == ("raw", "answer", "reasoning")
    assert raw["context"] < on["context"] < off["context"]
    assert on["routing"] != off["routing"]
    greedy = step(reasoning=True, temperature=0)
    assert greedy["sample_entropy_bits"] == 0
    assert greedy["routing"] == on["routing"] and greedy["entropy_bits"] == on["entropy_bits"]

    tokens = [on["candidates"][0]["id"]]
    thinking = step(reasoning=True, tokens=tokens)
    assert thinking["reasoning_tokens"] == 1 and thinking["context"] == on["context"] + 1
    tokens.append(thinking["end_reasoning"]["id"])
    closed = step(reasoning=True, tokens=tokens)
    assert closed["phase"] == "answer" and "end_reasoning" not in closed
    assert closed["reasoning_tokens"] == 1 and closed["answer_tokens"] == 0
    tokens.append(closed["candidates"][0]["id"])
    answer = step(reasoning=True, tokens=tokens)
    assert answer["answer_tokens"] == 1 and answer["context"] == on["context"] + 3


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("model", type=Path)
    model = parser.parse_args().model.resolve(strict=True)
    with tempfile.TemporaryDirectory() as data, serve(
        ROOT / "asterism", "--data", data, "--engine", INTERNAL, "-m", str(model),
        "--cache", "2G", "--ctx", "4096", "--no-spec", "--state-dir", "off", "--hotlist", "off"
    ) as url:
        check(url)
    print("Explorer reasoning, context, entropy and routing passed")
