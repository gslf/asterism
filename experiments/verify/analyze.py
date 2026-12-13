"""One row per trial. IDs and every vocabulary score are compared at generated positions."""
import csv
from collections import defaultdict
from pathlib import Path
import statistics
import sys

D=Path(__file__).parent/'data'

def read(stem):
    with (D/(stem+'.csv')).open() as f:
        return [{k:v if k in ('name','ids','hex') else float(v) for k,v in row.items()} for row in csv.DictReader(f)]

def write(stem,rows):
    with (D/(stem+'.csv')).open('w',newline='') as f:
        writer=csv.DictWriter(f,fieldnames=rows[0],lineterminator='\n')
        writer.writeheader()
        writer.writerows(rows)

def analyze(stem,rows):
    by=defaultdict(list)
    for row in rows:
        by[int(row['flags'])].append(row)
    summary=[]
    for mode,r in sorted(by.items()):
        def total(k):return sum(x[k] for x in r)
        n=total('tokens')
        steps=total('steps')
        drafts=total('drafted')
        assert total('checked')==n
        assert all(len(x['ids'].split())==x['tokens'] for x in r)
        if mode&2:assert total('rotations')==drafts
        if mode&1:assert total('small')==drafts
        times=[x['decode'] for x in r]
        base=sum(x['decode'] for x in by[0])
        b=by[0]
        assert [x['name'] for x in b]==[x['name'] for x in r]
        median=statistics.median(100*(a['decode']/v-1) for a,v in zip(b,times))
        mismatches=sum(x['ids']!=y['ids'] for x,y in zip(b,r))
        d=dict(flags=mode,tokens=int(n),tps=n/sum(times),gain=100*(base/sum(times)-1),median_gain=median,
               wins=sum(a['decode']>v for a,v in zip(b,times)),prefill=total('prefill'),decode=sum(times),
               steps=int(steps),drafts=int(drafts),accepted=int(total('accepted')),extra=int(total('extra')),
               extra_ok=int(total('extra_ok')),rewinds=int(total('rewinds')),rows=total('rows')/drafts if mode&1 else 248320,
               draft_ms=total('draft_head_ms')/drafts,main_ms=total('main_head_ms')/steps,
               att_ms=total('attention_ms')/steps,expert_ms=total('expert_ms')/steps,
               wait_ms=total('wait_ms')/n,ssd_mb=total('ssd')/n/1e6,
               different_texts=mismatches,different_vectors=int(total('mismatch')))
        summary.append(d)
        print(stem,mode,' '.join(f'{k}={v:.3f}' if type(v)==float else f'{k}={v}' for k,v in d.items() if k not in ('flags','prefill','decode')))
    write(stem+'_summary',summary)
    assert all(not x['different_vectors'] and not x['different_texts'] for x in summary)

def sweep(stem):
    rows=read(stem)
    refs={r['name']:r for r in rows if r['round']==0}
    timed=[r for r in rows if r['round']]
    expected={'scout':(5,5),'paired':(4,4)}
    n,m=expected[stem]
    assert len(refs)==n and len(timed)==n*m
    for r in timed:
        assert r['ids']==refs[r['name']]['ids'] and r['tokens']==48
    analyze(stem,timed)


def confirm():
    checks=[]
    ab=[]
    a1={r['name']:r for r in read('a1')}
    assert len(a1)==6
    for run in ('a1','b1','c1','c2','b2','a2'):
        rows=read(run)
        assert len(rows)==len(a1)
        for r in rows:
            ref=a1[r['name']]
            assert r['ids']==ref['ids'] and r['tokens']==r['checked'] and r['mismatch']==0
            checks.append(dict(run=run,name=r['name'],flags=int(r['flags']),checked=int(r['checked']),
                               matched=True,text=bytes.fromhex(r['hex']).decode(errors='replace')))
            if r['name'] not in ('lettura','sintesi'):
                assert r['tokens']==64
                ab.append(r)
    write('checks',checks)
    analyze('holdout',ab)
    pairs=[]
    for i in ('1','2'):
        x,y,z=(read(k+i)[:4] for k in ('a','b','c'))
        analyze('rep'+i,x+y+z)
        for group in (y,z):
            for a,b in zip(x,group):
                assert a['name']==b['name']
                if b['flags']==16:
                    # Identical proposal stream should not change even the number of passes.
                    assert all(a[k]==b[k] for k in ('steps','drafted','accepted'))
                pairs.append(dict(rep=i,name=a['name'],flags=int(b['flags']),tps_base=64/a['decode'],
                                  tps_test=64/b['decode'],gain=100*(a['decode']/b['decode']-1)))
    write('pairs',pairs)
    print('matched positions in optimized runs',sum(r['checked'] for r in checks if r['run'][0] in 'bc'))
    # Aggregate both repetitions of each prompt before measuring sensitivity to prompt mix.
    from itertools import product
    for m in (16,23):
        groups=defaultdict(list)
        for r in pairs:
            if r['flags']==m:groups[r['name']].append(r)
        assert len(groups)==4
        totals=[(sum(64/x['tps_base'] for x in group),sum(64/x['tps_test'] for x in group))
                for group in groups.values()]
        draws=sorted(100*(sum(x[0] for x in sample)/sum(x[1] for x in sample)-1)
                     for sample in product(totals,repeat=4))
        print('sensitivity to prompt mix',m,draws[6],draws[-7])
    all_runs=[*read('scout'),*read('paired')]
    num=sum(x['checked'] for x in all_runs if x['flags']!=0)+sum(x['checked'] for x in checks if x['flags']!=0)
    print('positions matched (optimized)',int(num),'scores',int(num)*248320)


def ablate():
    trials=[]
    audit=[]
    for rep in ('1','2'):
        base,full,light=(read(k+rep) for k in ('a','b','d'))
        assert len(base)==len(full)==len(light)==6
        for a,b,d in zip(base,full,light):
            assert d['flags']==7 and b['flags']==23
            assert a['ids']==b['ids']==d['ids'] and d['mismatch']==0 and d['tokens']==d['checked']
            assert all(b[k]==d[k] for k in ('name','tokens','steps','drafted','accepted','extra_ok','rewinds'))
            audit.append(dict(rep=rep,name=d['name'],tokens=int(d['tokens']),matched=True,
                              text=bytes.fromhex(d['hex']).decode(errors='replace')))
        for trial in (base,full,light):trials.extend(trial[:4])
    write('ablation_checks',audit)
    analyze('ablation',trials)
    print('additional verified positions',sum(x['tokens'] for x in audit))


if __name__=='__main__':
    for name in sys.argv[1:] or ('scout','paired','holdout','ablation'):
        if name=='holdout':confirm()
        elif name=='ablation':ablate()
        else:sweep(name)
