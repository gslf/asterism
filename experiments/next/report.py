"""Readable generations and pooled comparisons on the common speed tasks."""
from analyze import read, save, delta, interval, series, total


def report():
    screen, confirm, quality = (read(s) for s in ("screen", "confirm", "quality"))
    # Compare each variant to its own prompt's reference, once per task.
    texts, checks = [], 0
    for study, group in zip(("screen", "confirm", "quality"), (screen, confirm, quality)):
        for name, refs in group["O"].items():
            ref = refs[0]
            tests = [r for code, g in group.items() if code != "O" for r in g[name]]
            checks += sum(int(r["checked"]) for r in tests)
            texts.append(dict(study=study, name=name, tokens=ref["tokens"],
                              finish=ref["finish"], matched=len(tests),
                              output=bytes.fromhex(ref["hex"]).decode(errors="replace")))
    save("texts", texts)
    print(checks, "token comparisons,", checks * 248320, "scores")
    print(sum(int(t["tokens"]) for t in texts), "reference positions")
    pooled = []
    for code in "OATPY":
        g = screen[code] | confirm[code]
        base = screen["A"] | confirm["A"]
        orig = screen["O"] | confirm["O"]
        assert list(g) == list(base) == list(orig) and len(g) == 10
        a, t = series(base, "decode"), series(g, "decode")
        lo, hi = interval(a,t)
        n = total(g,"tokens")
        elapsed = sum(t) + total(g, "prefill")
        wins = sum(r < s for r,s in zip(t,a))
        pooled.append(dict(profile=code, tokens=int(n), tps=round(n/sum(t),4),
                           vs_A_pct=round(delta(sum(a),sum(t)),2), wins=wins,
                           lo_pct=lo, hi_pct=hi,
                           vs_original_pct=round(delta(total(orig,"decode"),sum(t)),2),
                           seconds=round(elapsed,3),
                           time_vs_A_pct=round(delta(elapsed,sum(a)+total(base,"prefill")),2),
                           mb_per_token=round(total(g,"ssd")/n/1e6,3),
                           mb_vs_A_pct=round(delta(total(g,"ssd"),total(base,"ssd")),2),
                           wait_ms_per_token=round(total(g,"wait_ms")/n,3),
                           third_ok=int(total(g,"third_ok")), third=int(total(g,"third"))))
    save("pooled",pooled)
    p = series(screen["P"] | confirm["P"], "decode")
    y = series(screen["Y"] | confirm["Y"], "decode")
    print("Y vs P", round(delta(sum(p), sum(y)), 2), interval(p, y))


if __name__ == "__main__":
    report()
