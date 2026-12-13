"""Audit greedy generation and compare paired trials. Run in experiments/next."""
import csv
import itertools
import random
import sys
from collections import defaultdict
from pathlib import Path
from statistics import mean

DATA = Path("data")
PROFILES = "OASVTPXZYF"
WIDTH = [0, 65536, 4096, 12288, 65536, 65536, 12288, 12288, 65536, 12288]
FLAGS = [0, 7, 7, 7, 23, 15, 23, 15, 31, 31]


def read(stem):
    plan = [line.split("\t") for line in Path(stem + ".tsv").read_text().splitlines()]
    with (DATA / (stem + ".csv")).open() as f:
        rows = list(csv.DictReader(f))
    assert len(rows) == sum(len(order) for _, order, _, _ in plan)
    assert len(set(t[0] for t in plan)) == len(plan)
    groups = defaultdict(lambda: defaultdict(list))
    it = iter(rows)
    for name, order, limit, _ in plan:
        assert order.startswith("O")
        for pos, code in enumerate(order):
            r = next(it)
            assert r["name"] == name and r["profile"] == code
            assert int(r["pos"]) == pos and int(r["round"]) == bool(pos)
            i = PROFILES.index(code)
            assert (int(r["flags"]), int(r["width"])) == (FLAGS[i], WIDTH[i])
            if not pos:
                ref = r
            assert all(r[k] == ref[k] for k in ("ids", "hex", "prompt", "finish", "tokens"))
            n = int(r["tokens"])
            assert 0 < n == int(r["checked"]) == len(r["ids"].split()) <= int(limit)
            assert int(r["mismatch"]) == float(r["worst"]) == 0
            assert n == int(limit) if r["finish"] == "length" else r["finish"] == "stop"
            assert float(r["decode"]) > 0 and float(r["prefill"]) > 0
            drafted = int(r["drafted"])
            assert drafted == sum(int(r[k]) for k in ("steps", "extra", "third"))
            assert int(r["third_ok"]) <= int(r["third"]) <= int(r["extra"]) <= int(r["steps"])
            assert int(r["small"]) == int(r["rotations"]) == (drafted if pos else 0)
            assert WIDTH[i] * drafted <= int(r["rows"]) <= (WIDTH[i]+4096) * drafted
            groups[code][name].append(r)
    return groups


def save(name, table):
    with (DATA / (name + ".csv")).open("w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=table[0], lineterminator="\n")
        writer.writeheader()
        writer.writerows(table)


def total(group, key):
    # For repeated measurements each prompt retains one vote.
    return sum(mean(float(r[key]) for r in repeats) for repeats in group.values())


def series(group, key):
    return [mean(float(r[key]) for r in reps) for reps in group.values()]


def delta(a, b):
    return 100 * (a / b - 1)


def interval(a, b):
    # Bootstrap prompt pairs, never individual tokens or repeated runs.
    rng = random.Random(42)
    dist = []
    for _ in range(10000):
        ix = rng.choices(range(len(a)), k=len(a))
        dist.append(delta(sum(a[i] for i in ix), sum(b[i] for i in ix)))
    dist.sort()
    return round(dist[249], 2), round(dist[9749], 2)


def compare(stem):
    groups = read(stem)
    names = list(groups["O"])
    print(stem, "matching non-reference token positions:",
          sum(int(r["checked"]) for code, g in groups.items() if code != "O"
              for reps in g.values() for r in reps))
    for name, reps in groups["O"].items():
        if reps[0]["finish"] == "stop":
            print(name, bytes.fromhex(reps[0]["hex"]).decode())
    summary, pairs = [], []
    base = series(groups["A"], "decode")
    orig = series(groups["O"], "decode")
    for code in PROFILES:
        if code not in groups:
            continue
        g = groups[code]
        assert list(g) == names
        runs = len(g[names[0]])
        assert all(len(reps) == runs for reps in g.values())
        times = series(g, "decode")
        entries = list(itertools.chain.from_iterable(g.values()))
        def count(k):
            return sum(int(r[k]) for r in entries)
        n, drafts = count("tokens"), count("drafted")
        seconds = sum(times)
        lo, hi = interval(base, times)
        row = dict(profile=code, runs=len(entries), tokens=n,
                   tps=round(n / runs / seconds, 4),
                   vs_O_pct=round(delta(sum(orig), seconds), 2),
                   vs_A_pct=round(delta(sum(base), seconds), 2),
                   lo_pct=lo, hi_pct=hi, wins_A=sum(t < b for t, b in zip(times, base)),
                   seconds_per_request=round((total(g, "prefill") + seconds) / len(names), 4),
                   mb_per_token=round(count("ssd") / n / 1e6, 3),
                   wait_ms_per_token=round(total(g, "wait_ms") * runs / n, 3),
                   draft_head_ms_per_proposal=round(total(g, "draft_head_ms") * runs / drafts, 3),
                   draft_rows=round(count("rows") / drafts) if code != "O" else 248320,
                   accept_pct=round(100 * count("accepted") / drafts, 2),
                   steps=count("steps"), accepted=count("accepted"), drafted=drafts,
                   second_ok=count("extra_ok"), second=count("extra"),
                   third_ok=count("third_ok"), third=count("third"))
        summary.append(row)
        print(*list(row.values()))
        for i, (name, reps) in enumerate(g.items()):
            pairs.append(dict(name=name, profile=code, tokens=reps[0]["tokens"],
                              decode=round(times[i], 6),
                              tps=round(int(reps[0]["tokens"]) / times[i], 4),
                              vs_A_pct=round(delta(base[i], times[i]), 2)))
    save(stem + "_summary", summary)
    save(stem + "_pairs", pairs)


if __name__ == "__main__":
    for stem in sys.argv[1:] or ["screen"]:
        compare(stem)
