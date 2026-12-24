import sys
from pathlib import Path
src=Path(sys.argv[1])
dest=Path('../../build/verify')
def patch(a,b):
    global s
    assert s.count(a)==1,a
    s=s.replace(a,b)
s=(src/'engine.c').read_text()
patch('#include "diag.h"','#include "diag.h"\n#include "lab.h"')
patch('    int tok = sampler_sample(&smp, logits,','    audit(0,logits);\n    int tok = sampler_sample(&smp, logits,')
patch('            const int c = sampler_dist(&smp, logits + (size_t)a * Q_VOCAB,','            audit(res->gen_tokens+a,logits+(size_t)a*Q_VOCAB);\n            const int c = sampler_dist(&smp, logits + (size_t)a * Q_VOCAB,')
patch('                vt[i + 1] = d;', '''                vt[i + 1] = d;
                if ((flags & EXTEND) && k==2 && !i && !confident(qlog,d)) k=1;''')
patch('            g_diag.verify_steps++;','''            g_diag.verify_steps++;
            if(k==2) {stats.extra++;stats.extra_ok+=a==2;}''')
patch('            rec_copy(&e->st, &e->snap[keep_i]);','''            if (flags & ROTATE) {
                q_state *s=&e->snap[keep_i];
                float *p=e->st.S; e->st.S=s->S; s->S=p;
                p=e->st.conv; e->st.conv=s->conv; s->conv=p;
                p=e->st.ple_conv; e->st.ple_conv=s->ple_conv; s->ple_conv=p;
                stats.rewind++;
            } else rec_copy(&e->st, &e->snap[keep_i]);''')
(dest/'engine.c').write_text(s)
s=(src/'model_fwd.c').read_text()
patch('#include "vmath.h"','#include "vmath.h"\n#include "lab.h"')
patch('    free(ex);\n    free(cand);','''    if ((flags & SMALL) && g_diag.phase != PH_DRAFT) remember(cand,nc);
    free(ex);
    free(cand);''')
patch('    head_project(e, &e->head_screen, rows, n_logits, out_logits);','''    if ((flags & SMALL) && g_diag.phase == PH_DRAFT && n_logits==1)
        screen(e,rows,out_logits);
    else head_project(e, &e->head_screen, rows, n_logits, out_logits);''')
patch('            float kv[Q_DN_DV] = {0}, d[Q_DN_DV], o[Q_DN_DV] = {0};','''            // After the first verified input, keep the old state as its own checkpoint.
            float *target = ((flags & ROTATE) && t>0 && t<=e->snap_n)
                ? e->snap[t-1].S+((size_t)j->li*Q_DN_NV+h)*hs : S;
            float kv[Q_DN_DV] = {0}, d[Q_DN_DV], o[Q_DN_DV] = {0};''')
patch('                    _mm256_storeu_ps(Sr + c, sv);\n                    _mm256_storeu_ps(kv + c,','''                    _mm256_storeu_ps(target + (size_t)r*Q_DN_DV + c, sv);
                    _mm256_storeu_ps(kv + c,''')
patch('            for (int c = 0; c < Q_DN_DV; c++) d[c] = (v[c] - kv[c]) * beta;', '''            S=target;
            for (int c = 0; c < Q_DN_DV; c++) d[c] = (v[c] - kv[c]) * beta;''')
patch('            if (t < e->snap_n)                  // speculative verify:','            if (!(flags & ROTATE) && t < e->snap_n) // speculative verify:')
patch('    e->n_past += n;\n    memcpy(e->x_last,','''    // Re-label only S. Convolution and PLE already have their standard ordering.
    if ((flags & ROTATE) && e->snap_n>0) {
        if (e->snap_n!=n-1) asterism_die("unexpected verification layout");
        float *p=e->st.S;
        for(int i=0;i<e->snap_n;i++){
            float *next=e->snap[i].S;
            e->snap[i].S=p;
            p=next;
        }
        e->st.S=p;
        stats.rotates+=e->snap_n;
    }
    e->n_past += n;
    memcpy(e->x_last,''')
patch('                ec_prefetch(e->ec, l + 1, ps[k], 0.5f, EC_FULL);','''                if ((flags & FILTER) && g_diag.phase==PH_VERIFY && !mask[l+1][k]) {
                    stats.filtered++;
                    continue;
                }
                ec_prefetch(e->ec, l + 1, ps[k], 0.5f, EC_FULL);''')
(dest/'model_fwd.c').write_text(s)
s=(src/'quant.c').read_text()
key='void asterism_matmul_rows(const asterism_qmat *m, const asterism_act *acts, int nt, float *Y, int ldy, int r0, int r1) {\n    switch (m->type) {'
patch(key, '#include "paired.inc"\n'+key.split('    switch')[0]+'''    if ((flags & 16) && (nt==2 || nt==3) && (m->type==ASTERISM_T_Q4L || m->type==ASTERISM_T_Q8G)) {
        pairs_dispatch(m,acts,nt,Y,ldy,r0,r1);
        return;
    }
    switch (m->type) {''')
(dest/'quant.c').write_text(s)
