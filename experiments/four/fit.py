"""Fit on the drift corpus only. No evaluation prompt is used here."""
import csv
from pathlib import Path
import numpy as np
import torch

torch.set_num_threads(6)
root = Path('../../build/four')
rank = 1344
with open('data/svd.csv','w') as f:
    print('layer,rank,energy,rank99,rank999,rank9999',file=f)
    for layer in (5,10,14,21,29,38):
        w = torch.from_numpy(np.fromfile(root/f'w{layer}.bin',np.float32).reshape(6144,2560))
        values, v = torch.linalg.eigh(w.T @ w)
        curve = values.double().clamp(min=0).flip(0).cumsum(0)/values.double().clamp(min=0).sum()
        print(layer,rank,curve[rank-1].item(),*[int((curve<q).sum())+1 for q in (.99,.999,.9999)],sep=',',file=f,flush=True)
        a = v[:,-rank:].T.contiguous()
        with (root/f'f{layer}.bin').open('wb') as out:
            a.numpy().tofile(out)
            (w @ a.T).numpy().tofile(out)

gram = np.fromfile(root/'gram.bin',np.float64).reshape(48,4,4)
s,v = np.linalg.eigh(gram)
assert np.all(s>0)
energy = np.cumsum(s[:,::-1],axis=1) / s.sum(axis=1,keepdims=True)
active = np.argsort(energy[:47,2])[-4:]
coeff = np.zeros((48,3,4),np.float32)
coeff[active] = v[active,:,1:].transpose(0,2,1)
coeff.tofile(root/'pca.bin')
with open('data/pca.csv','w') as f:
    print('layer,energy1,energy2,energy3,active', file=f)
    for i,x in enumerate(energy):
        print(i+1,*x,int(i in active),sep=',',file=f)

# Forecast budget from the previous independent trace.
rows=list(csv.DictReader(open('../drift/data/predictions.csv')))
prior = {}
for k in range(1,11):
    subset=[r for r in rows if int(r['rank'])==k]
    prior[k]=sum(int(r['absent_hits']) for r in subset)/sum(int(r['absent']) for r in subset)
m=np.zeros((48,10),np.uint8)
for r in rows:
    k=int(r['rank'])
    score=(int(r['absent_hits'])+20*prior[k])/(int(r['absent'])+20)
    m[int(r['layer'])-1,k-1]=int(score>=.32)
m.tofile(root/'mask.bin')
sensitivity=[float(r['drop2_rel']) for r in csv.DictReader(open('../drift/data/layers.csv'))]
np.array(sensitivity,dtype=np.float32).tofile(root/'sensitivity.bin')
print('PCA layers',active+1,'mask',m.sum())
