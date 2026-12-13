"""Analysis with paired resampling by request. Standard library only."""
import csv
import json
import math
import random
import re
import sqlite3
import statistics
import sys
from pathlib import Path

D = Path(__file__).parent / 'data'
MODES = ['base', 'svd', 'pca', 'prefetch', 'experts']
KEY = {k:v for k,v,_ in json.loads((D.parent/'qa.json').read_text())}


def read(name):
    with (D/(name+'.csv')).open() as f:
        return list(csv.DictReader(f))


def write(name, rows):
    with (D/(name+'.csv')).open('w', newline='') as f:
        w=csv.DictWriter(f, fieldnames=rows[0], lineterminator='\n')
        w.writeheader()
        w.writerows(rows)


def responses(rows):
    results = {}
    for r in rows:
        mode = int(r['mode'])
        key = (r['name'],mode)
        assert key not in results and len(r['ids'].split())==int(r['tokens'])
        if mode==3 and int(r['drafted']): assert int(r['filtered'])>0
        if mode==4: assert 0<int(r['skipped'])<2*int(r['decisions'])
        r['text']=bytes.fromhex(r['hex']).decode(errors='replace')
        results[key]=r
    return results


def paired_interval(b, v):
    rng = random.Random(73819)
    values=[]
    for _ in range(20000):
        ix=rng.choices(range(len(b)),k=len(b))
        values.append(100*(sum(b[i] for i in ix)/sum(v[i] for i in ix)-1))
    values.sort()
    return values[500],values[19499]


def perf(rows, label, n):
    items=responses([r for r in rows if r['name']!='warm'])
    jobs=sorted({k for k,m in items})
    assert len(items)==n*5 and len(jobs)==n
    base=[float(items[k,0]['decode']) for k in jobs]
    stats=[]
    for m,method in enumerate(MODES):
        selected=[items[k,m] for k in jobs]
        def total(key):
            return sum(float(r[key]) for r in selected)
        seconds=[float(r['decode']) for r in selected]
        assert all(int(r['tokens'])==48 and int(r['drafted'])>0 for r in selected)
        tokens=int(total('tokens'))
        lo,hi=paired_interval(base,seconds)
        exact=sum(r['ids']==items[r['name'],0]['ids'] for r in selected)
        if m==3: assert exact==len(jobs)
        stats.append(dict(method=method,tokens=tokens,tps=tokens/sum(seconds),
                          delta_pc=100*(sum(base)/sum(seconds)-1),boot_low=lo,boot_high=hi,
                          wins=sum(a<b for a,b in zip(seconds,base)),full_matches=exact,
                          prefill_mean_s=total('prefill')/n,elapsed_s=total('prefill')+total('decode'),
                          ssd_mb_tok=total('ssd')/1e6/tokens,wait_ms_tok=total('wait')*1000/tokens,
                          accept_pc=100*total('accepted')/total('drafted'),
                          experts=10-total('skipped')/max(1,total('decisions'))))
    write(label+'_summary',stats)
    print(label)
    for r in stats:
        print(r['method'],*(f'{k}={r[k]:.3f}' for k in ('tps','delta_pc','boot_low','boot_high','full_matches','ssd_mb_tok','wait_ms_tok','experts')))


def forced(rows):
    by={(r['name'],int(r['mode']),int(r['pos'])):r for r in rows}
    jobs=sorted({k for k,m,p in by})
    assert len(jobs)==4 and len(rows)==len(by)==4*5*48
    stats=[]
    for m,method in enumerate(MODES):
        for scope in [*jobs,'all']:
            selected=[by[k,m,p] for k in jobs if scope in ('all',k) for p in range(48)]
            for r in selected:
                base=by[r['name'],0,int(r['pos'])]
                assert r['target']==base['target'] and r['base_top']==base['top']
                assert float(r['kl'])>=-1e-8 and 0<=float(r['tv'])<=1
                if m in (0,3): assert r['equal']=='1'
            def avg(key):
                return statistics.fmean(float(r[key]) for r in selected)
            ag=dict(method=method,scope=scope,positions=len(selected),
                    top_agreement=sum(r['top']==r['base_top'] for r in selected),
                    exact_vectors=sum(int(r['equal']) for r in selected),
                    target_top=sum(r['top']==r['target'] for r in selected),
                    nll=avg('nll'),ppl=math.exp(avg('nll')),kl=avg('kl'),tv=avg('tv'),
                    max_tv=max(float(r['tv']) for r in selected))
            stats.append(ag)
            if scope=='all': print(ag)
    write('forced_summary',stats)


def sql_pass(text):
    sql=re.sub(r'^\s*```(?:sql|sqlite)?\s*|\s*```\s*$','',text,flags=re.I).strip()
    if not re.match('^SELECT\\s',sql,re.I):return 0
    cases=[[('Lu',101),('Gi',100),('Bo',70),('Bo',31),('Ed',190),('En',40)],
           [('A',100),('B',0),('A',1),('C',110),('C',-15),('E',None)],[],[('b',99),('a',101),('c',101),('b',2)]]
    score=0
    for data in cases:
        with sqlite3.connect(':memory:') as db:
            db.execute('create table vendite(cliente TEXT, importo INTEGER)')
            db.executemany('insert into vendite values (?,?)',data)
            expected=db.execute('SELECT cliente, sum(importo) FROM vendite GROUP BY cliente HAVING sum(importo)>100 ORDER BY 2 DESC, 1 ASC').fetchall()
            db.commit()
            db.set_progress_handler(lambda:1,20000)
            db.set_authorizer(lambda op, a,b,*_: sqlite3.SQLITE_OK if op in
                (sqlite3.SQLITE_SELECT,sqlite3.SQLITE_READ) or (op==sqlite3.SQLITE_FUNCTION and b=='sum') else sqlite3.SQLITE_DENY)
            try:
                score+=db.execute(sql).fetchall()==expected
            except sqlite3.Error:
                pass
    return score


def quality(rows):
    items=responses(rows)
    assert len(rows)==60
    results=[]
    summary=[]
    for m,method in enumerate(MODES):
        correct=lost=gained=matches=0
        for name,expect in KEY.items():
            def parse(i):
                s=items[name,i]['text'].strip()
                letters=re.sub(r'\s+','',s).upper()
                return letters if re.fullmatch('[ABCD]{4}',letters) else '----'
            pred,base=parse(m),parse(0)
            hit=sum(a==b for a,b in zip(pred,expect))
            correct+=hit
            lost+=sum(a==b!=c for a,b,c in zip(base,expect,pred))
            gained+=sum(a!=b==c for a,b,c in zip(base,expect,pred))
            results.append(dict(method=method,task=name,expected=expect,predicted=pred,correct=hit,
                                text=items[name,m]['text']))
        for (k,i),r in items.items():
            if i==m and r['ids']==items[k,0]['ids']:matches+=1
        if m==3: assert matches==12
        checks=sql_pass(items['sql',m]['text'])
        print(method,correct,'lost',lost,'gained',gained,'identical',matches,'sql',checks)
        summary.append(dict(method=method,correct=correct,lost=lost,gained=gained,matched_prompts=matches,
                            sql_cases=checks,emitted=sum(int(r['tokens']) for (k,i),r in items.items() if i==m)))
    write('answers',results)
    write('quality_summary',summary)
    with (D/'open.md').open('w') as f:
        for name in ('riassunto','sql','sconto','spiega'):
            f.write(f'## {name}\n\n')
            for m,method in enumerate(MODES):
                r=items[name,m]
                f.write(f"### {method} · {r['finish']}\n\n{r['text']}\n\n")


def repeat_io():
    stats=[]
    for run in ['restart','reverse','both']:
        datasets=['restart','reverse'] if run=='both' else [run]
        a,b=([r for part in datasets for r in read(f'{part}-{m}')] for m in (0,3))
        assert len(a)==len(b)==4*len(datasets)
        for x,y in zip(a,b):
            assert all(x[k]==y[k] for k in ('name','tokens','ids','drafted','accepted','finish'))
            assert int(y['filtered'])>0
        for rows in [a,b]:
            def total(k):
                return sum(float(row[k]) for row in rows)
            stats.append(dict(run=run,mode=rows[0]['mode'],tokens=int(total('tokens')),
                              tps=total('tokens')/total('decode'),
                              ssd_mb_tok=total('ssd')/total('tokens')/1e6,
                              wait_ms_tok=total('wait')/total('tokens')*1000,
                              total_s=total('decode')+total('prefill')))
        base,new=stats[-2:]
        print(run,{k:round((new[k]/base[k]-1)*100,3) for k in ('tps','ssd_mb_tok','wait_ms_tok','total_s')})
    changes=[dict(trial=part,name=x['name'],base_tps=48/float(x['decode']),
                  prefetch_tps=48/float(y['decode']),delta_pc=100*(float(x['decode'])/float(y['decode'])-1))
             for part in ('restart','reverse') for x,y in zip(read(part+'-0'),read(part+'-3'))]
    print('Median paired change (%)',statistics.median(c['delta_pc'] for c in changes))
    write('prefetch_pairs',changes)
    write('prefetch_summary',stats)


def audit():
    all_outputs=[]
    for label, rows in [('speed',[r for r in read('speed') if r['name']!='warm']),
                        ('quality',read('quality')),
                        ('restart',sum([read(f'restart-{m}') for m in range(5)],[])),
                        ('reverse',read('reverse-0')+read('reverse-3'))]:
        items=responses(rows)
        for (name,m),r in items.items():
            ref=items[name,0]
            if m==3:
                assert all(r[k]==ref[k] for k in ('tokens','ids','finish','drafted','accepted'))
            if label=='quality': assert r['finish']=='stop'
            all_outputs.append(dict(series=label,name=name,method=MODES[m],tokens=r['tokens'],
                                    exact=int(r['ids']==ref['ids']),text=r['text']))
    write('texts',all_outputs)
    assert len(all_outputs)==138
    io=[r for r in all_outputs if r['method']=='prefetch']
    print('Matched prefetch requests and tokens:',len(io),sum(int(r['tokens']) for r in io))
    print('Generated:',sum(int(r['tokens']) for r in all_outputs))


if __name__=='__main__':
    targets=sys.argv[1:] or ['speed','quality','restart','reverse']
    if 'speed' in targets: perf(read('speed'),'speed',10)
    if 'quality' in targets:
        forced(read('scores'))
        quality(read('quality'))
    if 'restart' in targets: perf(sum([read(f'restart-{m}') for m in range(5)],[]),'restart',4)
    if 'reverse' in targets: repeat_io()
    if len(sys.argv)==1: audit()
