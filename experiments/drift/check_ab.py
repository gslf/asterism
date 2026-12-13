"""Check pair completeness and compare throughput and verify-phase counters."""
import csv
import sys
from pathlib import Path


def summarize(rows):
    tokens = sum(int(r['tokens']) for r in rows)
    seconds = sum(float(r['decode_s']) for r in rows)
    read = sum(int(r['ssd_verify_bytes']) for r in rows)
    wait = sum(float(r['wait_verify_s']) for r in rows)
    return tokens / seconds, read / tokens / 1e6, wait / tokens * 1e3


def main(path):
    with path.open() as f:
        rows = list(csv.DictReader(f))
    tasks = ['spiegazione', 'dialogo', 'piano', 'codice']
    pairs = {(r['rep'], r['task'], r['limit']): r for r in rows}
    assert len(pairs) == len(rows) == 16
    matched = total = 0
    for rep in ('1', '2'):
        for task in tasks:
            a, b = [pairs[rep, task, k] for k in ('10', '5')]
            x, y = [r['ids'].split() for r in (a, b)]
            assert len(x) == int(a['tokens']) == int(b['tokens']) == len(y) == 64
            matched += sum(i == j for i, j in zip(x, y))
            total += len(x)
            if a['drafted'] != b['drafted'] or a['accepted'] != b['accepted']:
                print('MTP counters differ', rep, task)
    print('Matching IDs:', matched, '/', total)
    print('10 vs 5, tokens/s, MB/token, wait ms/token, relative difference (%)')
    for key in ['overall', '1', '2'] + tasks:
        subset = [r for r in rows if key in ('overall', r['task'], r['rep'])]
        a, b = [summarize([r for r in subset if r['limit'] == k]) for k in ('10', '5')]
        print(key, *(f'{x:.3f} -> {y:.3f} ({100*(y/x-1):+.2f}%)' for x, y in zip(a, b)))
    if matched != total:
        raise SystemExit('Token mismatch')


if __name__ == '__main__':
    main(Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).parent / 'data/ab.csv')
