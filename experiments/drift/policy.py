"""Leave one prompt out. Replay candidate priorities, keeping cache residency fixed."""
import sys
from pathlib import Path
from statistics import correlation

from analyze import read, group, total, write


def cutoff(train, scores):
    # Match the volume of top-5 requests on the training prompts alone.
    budget = sum(r['absent'] for r in train if r['rank'] <= 5)
    bins = {}
    for r in train:
        score = scores[r['layer'], r['rank']]
        bins[score] = bins.get(score, 0) + r['absent']
    issued = 0
    best = (budget, 2.0)
    for score, count in sorted(bins.items(), reverse=True):
        issued += count
        best = min(best, (abs(issued - budget), score))
    return best[1]


def main(raw, dest):
    rows = read(raw / 'layers.csv')
    layers = read(dest / 'layers.csv')[1:]
    rates = group(rows, 'layer')
    actual = [total(rates[l['layer'],], 'forecast_hits') / total(rates[l['layer'],], 'positions') for l in layers]
    for key in ('res_cos_prev_layer', 'router_cos_prev_layer'):
        print('Correlation across layers with forecast precision', key, correlation([l[key] for l in layers], actual))
    out = []
    for (task,), test in group(rows, 'task').items():
        train = [r for r in rows if r['task'] != task]
        by_rank = group(train, 'rank')
        scores = {}
        for key, sample in group(train, 'layer', 'rank').items():
            pool = by_rank[key[1],]
            prior = total(pool, 'absent_hits') / total(pool, 'absent')
            # Regularize sparse layer/rank bins with 20 pseudo-observations at the rank mean.
            scores[key] = (total(sample, 'absent_hits') + 20 * prior) / (total(sample, 'absent') + 20)
        early = [r for r in test if r['rank'] <= 5]
        threshold = cutoff(train, scores)
        selected = [r for r in test if scores[r['layer'], r['rank']] >= threshold]
        out.append(dict(task=task, absent=total(test, 'absent'), useful=total(test, 'absent_hits'),
                        top5=total(early, 'absent'), top5_hits=total(early, 'absent_hits'),
                        scored=total(selected, 'absent'), scored_hits=total(selected, 'absent_hits')))
    write(dest / 'replay.csv', out)
    print({k:total(out,k) for k in list(out[0])[1:]})


if __name__ == '__main__':
    main(*map(Path, sys.argv[1:]))
