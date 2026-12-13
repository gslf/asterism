"""Contrasti tra varianti su richieste identiche, cambiando un solo fattore."""
from analyze import read, series, total, delta, interval, save
import sys


def effects(stem):
    groups = read(stem)
    out = []
    for factor, pairs in {
        "shortlist_8k": ["AS"],
        "shortlist_16k": ["AV", "TX", "PZ", "YF"],
        "third": ["AT", "PY", "VX", "ZF"],
        "prefetch": ["AP", "TY", "VZ", "XF"]
    }.items():
        for a,b in pairs:
            if a not in groups or b not in groups:
                continue
            x, y = groups[a], groups[b]
            t, u = series(x, "decode"), series(y, "decode")
            lo, hi = interval(t, u)
            if factor == "prefetch":
                # A filter on advance reads may not change MTP decisions.
                for k in ("steps","drafted","accepted","extra","extra_ok","third","third_ok","rows"):
                    assert series(x,k) == series(y,k), (a,b,k)
            out.append(dict(factor=factor, base=a, experiment=b,
                speed_pct=round(delta(sum(t),sum(u)),2),
                wins=sum(i<j for i,j in zip(u,t)), lo_pct=lo, hi_pct=hi,
                reads_pct=round(delta(total(y,"ssd"),total(x,"ssd")),2),
                wait_delta_ms_token=round((total(y,"wait_ms")-total(x,"wait_ms"))/total(x,"tokens"),3),
                steps_delta=round(total(y,"steps")-total(x,"steps"))))
    save(stem+"_effects",out)


if __name__ == "__main__":
    for stem in sys.argv[1:] or ["screen", "confirm"]:
        effects(stem)
