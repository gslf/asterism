"""Paired test of an adaptive third draft with prefetch enabled in both arms."""
import itertools
from statistics import median
from analyze import read, series, total, delta, interval, save


def compare():
    groups = read("third")
    p, y = groups["P"], groups["Y"]
    assert list(p) == list(y) and len(p) == 10
    assert sum(r[0]["pos"] == "1" for r in p.values()) == 5
    a, b = series(p, "decode"), series(y, "decode")
    rows = []
    for i, name in enumerate(p):
        for arm in (p, y):
            r, s = arm[name]
            assert int(r["pos"]) + int(s["pos"]) == 5
            assert all(r[k] == s[k] for k in ("steps", "drafted", "accepted", "third", "third_ok"))
        first, second = [delta(float(u["decode"]), float(v["decode"])) for u,v in zip(p[name], y[name])]
        n = int(p[name][0]["tokens"])
        rows.append(dict(name=name, tokens=n, two_tps=round(n/a[i], 4), three_tps=round(n/b[i], 4),
                         first_pct=round(first, 3), second_pct=round(second, 3),
                         change_pct=round(delta(a[i], b[i]), 3), third=y[name][0]["third"],
                         accepted_third=y[name][0]["third_ok"], two_steps=p[name][0]["steps"],
                         three_steps=y[name][0]["steps"]))
    save("third_pairs", rows)
    per_round = [delta(*(sum(float(reps[i]["decode"]) for reps in arm.values()) for arm in (p,y)))
                 for i in range(2)]
    lo, hi = interval(a,b)
    # Exact paired sign flips on elapsed times, with both repeats kept together.
    d = [u-v for u,v in zip(a,b)]
    stat = abs(sum(d))
    extreme = sum(abs(sum(t*s for t,s in zip(d,signs))) >= stat-1e-10
                  for signs in itertools.product([-1,1],repeat=len(d)))
    speed = delta(sum(a), sum(b))
    n = int(total(p,"tokens"))
    result = dict(tokens_per_round=n, two_tps=n/sum(a), three_tps=n/sum(b), change_pct=speed,
                  first_pct=per_round[0], second_pct=per_round[1], lo_pct=lo, hi_pct=hi,
                  wins=sum(t>0 for t in d), median_pct=median(delta(u,v) for u,v in zip(a,b)),
                  paired_p=extreme/2**len(d), third_ok=total(y,"third_ok"), third=total(y,"third"),
                  two_steps=total(p,"steps"), three_steps=total(y,"steps"),
                  latency_pct=delta(sum(b)+total(y,"prefill"),sum(a)+total(p,"prefill")),
                  verified_positions=4*n,
                  enable=speed>=2 and min(per_round)>0 and lo>0)
    save("third_summary", [result])
    print(result)


if __name__ == "__main__":
    compare()
