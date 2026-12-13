"""Aggregate independently per matrix and layer. Uses only Python's standard library."""
import csv
import json
import sys
from pathlib import Path
from statistics import fmean, median
from collections import Counter, defaultdict

def read(path):
    with path.open() as stream:
        return [{k:(v if k in ('task','matrix') else None if not v else
                    int(v) if v.isdigit() else float(v)) for k,v in row.items()}
                for row in csv.DictReader(stream)]

def group(data, *keys):
    result = defaultdict(list)
    for row in data:
        result[tuple(row[k] for k in keys)].append(row)
    return result

def write(path,rows):
    with path.open('w',newline='') as stream:
        writer=csv.DictWriter(stream,fieldnames=list(rows[0]),lineterminator='\n')
        writer.writeheader()
        writer.writerows(rows)

def mean(rows,k):
    values=[row[k] for row in rows if row[k] is not None]
    return fmean(values) if values else None

def total(rows,k):
    return sum(row[k] for row in rows if row[k] is not None)

def validate(pairs,matrices,forecasts,seq):
    counts=Counter(r['task'] for r in seq)
    print('Tokens',counts)
    by_task=group(seq,'task')
    for t,n in counts.items():
        assert [x['position'] for x in by_task[t,]]==list(range(1,n+1))
    assert len(pairs)==48*(sum(counts.values())-len(counts))
    assert len(forecasts)==470*len(counts)
    assert len(group(forecasts,'task','layer','rank'))==len(forecasts)
    for (task,layer),rows in group(pairs,'task','layer').items():
        assert [r['position'] for r in rows]==list(range(2,counts[task]+1))
        assert all((r['state_rel'] is None)==(layer%4==0) for r in rows)
    assert len(group(matrices,'task','layer','matrix'))==len(matrices)
    for row in matrices:
        assert row['equal_scaled']<=row['equal_codes']<=row['groups']
        if row['groups']:
            assert row['groups']*64==row['inputs']*row['pairs']
        if not row['matrix'].startswith('expert.'):
            assert row['pairs']==counts[row['task']]-1
    assert sum(r['pairs'] for r in matrices if r['matrix']=='expert.down')==total(pairs,'overlap')
    for row in forecasts:
        assert row['positions']==counts[row['task']]
        assert row['absent_hits']<=row['absent']<=row['positions']
    prev=Path(__file__).resolve().parents[1]/'token_io'/'results.jsonl'
    if prev.exists():
        for r in map(json.loads,prev.read_text().splitlines()):
            if not r['round'] and r['variant']=='base' and r['task'] in counts:
                ids=[p['id'] for p in by_task[r['task'],]][:len(r['ids'])]
                print(r['task'],'previous MTP output matches',sum(x==y for x,y in zip(ids,r['ids'])),len(ids))

def summary(rows):
    measures=list(rows[0])[3:]
    return dict(pairs=len(rows),**{k:mean(rows,k) for k in measures},
                drop2_median=median(r['drop2_rel'] for r in rows),
                drop2_below1=sum(r['drop2_rel']<.01 for r in rows)/len(rows),
                same_set=sum(r['overlap']==10 for r in rows)/len(rows))

def merge(rows):
    n=total(rows,'pairs')
    out=dict(pairs=n)
    for k in ('cos_input','rel_input','cos_output','rel_output'):
        out[k]=sum(r[k]*r['pairs'] for r in rows)/n if rows[0][k] is not None else None
    for k in ('identical_input','identical_output','rel_le10','groups','equal_codes','equal_scaled',
              'zero_groups','equal_bytes','zero_bytes'):
        out[k]=total(rows,k)
    return out

def main(folder,dest):
    dest.mkdir(exist_ok=True,parents=True)
    pairs,mats,forecasts,seq=[read(folder/(f+'.csv')) for f in ('pairs','matrices','layers','tokens')]
    validate(pairs,mats,forecasts,seq)
    for name,keys in [('layers',['layer']),('tasks',['task']),('task_layers',['task','layer'])]:
        write(dest/(name+'.csv'),[dict(**dict(zip(keys,key)),**summary(rows))
                                   for key,rows in group(pairs,*keys).items()])
    write(dest/'matrices.csv',[dict(layer=l,matrix=k,**merge(rows))
                               for (l,k),rows in group(mats,'layer','matrix').items()])
    write(dest/'stages.csv',[dict(matrix=k,**merge(rows)) for (k,),rows in group(mats,'matrix').items()])
    write(dest/'predictions.csv',[dict(layer=l,rank=k,**{f:total(rows,f) for f in
           ['positions','forecast_hits','absent','absent_hits']}) for (l,k),rows in group(forecasts,'layer','rank').items()])
    print('Overall', summary(pairs))
    print('Heads equal',total(pairs,'heads_equal'),'/',sum(r['state_rel'] is not None for r in pairs)*48)
    print('Quantized', {k: total(mats,k) for k in ('groups','equal_codes','equal_scaled','zero_groups','equal_bytes','zero_bytes')})

if __name__=='__main__':
    main(*map(Path,sys.argv[1:]))
