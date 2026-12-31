#include "internal.h"
#include "../forward/vector.h"

typedef struct { asterism_engine *e; block *l; int pos, n; } attention;

static void l2(float *x) {
    float r = 1.f/sqrtf(dot_f32(x,x,128)+1e-6f);
    for (int i = 0; i < 128; i++) x[i] *= r;
}

// One 64 x 128 matrix per head. Four banks retain all potential commit points
// of a verification pass without copying the recurrent state on rewind.
static void gdp_task(void *ctx, int64_t lo, int64_t hi, int tid) {
    attention *j = ctx;
    block *l = j->l;
    scratch *s = j->e->s;
    for (int h = lo; h < hi; h++) {
        for (int t = 0; t < j->n; t++) {
            int p = j->pos + t;
            recurrent *prev = l->bank[p&3], *next = l->bank[(p+1)&3];
            float q[128], k[3][128], v[3][64];
            for (int part = 0; part < 7; part++) {
                int width = part < 4 ? 128 : 64;
                int off = (part < 4 ? part*H : 4*H+(part-4)*1536) + width*h;
                float *out = part == 0 ? q : part < 4 ? k[part-1] : v[part-4];
                for (int i = 0; i < width; i++) {
                    int c = off+i;
                    const float *w = l->conv+4*c;
                    float a = prev->conv[0][c], b = prev->conv[1][c], d = prev->conv[2][c], x = s->qkv[t][c];
                    next->conv[0][c] = b;
                    next->conv[1][c] = d;
                    next->conv[2][c] = x;
                    out[i] = siluf(w[0]*a + w[1]*b + w[2]*d + w[3]*x);
                }
                if (part < 4) l2(out);
            }
            float decay = expf(l->a[h]*softplusf(s->control[t][h]+l->dt[h]));
            float beta[3];
            for (int u = 0; u < 3; u++) beta[u] = sigmoidf(s->control[t][24+u*24+h]);
            float *o = s->att[t]+h*64;
            for (int r = 0; r < 64; r++) {
                const float *src = prev->state[h][r];
                float *row = next->state[h][r];
                for (int d = 0; d < 128; d++) row[d] = src[d]*decay;
                for (int u = 0; u < 3; u++) {
                    float delta = (v[u][r]-dot_f32(row,k[u],128))*beta[u];
                    for (int d = 0; d < 128; ++d) row[d] += delta*k[u][d];
                }
                o[r] = dot_f32(row,q,128)*(1.f/sqrtf(128.f))*siluf(s->gate[t][64*h+r]);
            }
            rmsnorm(o,o,l->norm+h*64,64);
        }
    }
}

static void layer_norm(float *dst, const float *x, const float *w, const float *b, int n) {
    double sum = 0, sq = 0;
    for (int i = 0; i < n; ++i) sum += x[i];
    float mean = (float)(sum/n);
    for (int i = 0; i < n; ++i) { float d = x[i]-mean; sq += d*d; }
    float inv = 1.f/sqrtf((float)(sq/n)+1e-6f);
    for (int i = 0; i < n; ++i) dst[i] = (x[i]-mean)*inv*w[i]+b[i];
}

static void index_task(void *ctx, int64_t lo, int64_t hi, int tid) {
    attention *j = ctx;
    scratch *s = j->e->s;
    float *scores = j->e->scores+(size_t)tid*j->e->ctx;
    for (int t = lo; t < hi; t++) {
        int n = j->pos+t+1;
        if (n <= KEEP) continue;
        for (int i = 0; i < n; i++) {
            float a = 0;
            for (int h = 0; h < 4; h++) {
                float dot = dot_f16(j->l->index+(size_t)i*IDX,s->query[t]+h*IDX,IDX);
                a += fmaxf(0,dot)*s->proj[t][h];
            }
            scores[i] = a;
        }
        topk_f32(scores,n,KEEP,s->indices[t]);
    }
}

static void mqa_task(void *ctx, int64_t lo, int64_t hi, int tid) {
    attention *j = ctx;
    scratch *s = j->e->s;
    float *scores = j->e->scores+(size_t)tid*j->e->ctx;
    for (int th = lo; th < hi; th++) {
        int t = th/16, h = th%16, n = j->pos+t+1;
        const int *ids = n > KEEP ? s->indices[t] : NULL;
        n = ASTERISM_MIN(n,KEEP);
        float *q = s->qkv[t]+h*KV, *out = s->att[t]+h*KV;
        memset(out,0,sizeof(float)*KV);
        for (int i = 0; i < n; ++i)
            scores[i] = dot_f16(j->l->keys+(size_t)(ids ? ids[i] : i)*KV,q,KV) * (1.f/16);
        softmax_inplace(scores,n);
        for (int i = 0; i < n; ++i)
            axpy_f16(out,scores[i],j->l->values+(size_t)(ids ? ids[i] : i)*KV,KV);
    }
}

void nano_attention(asterism_engine *e, block *l, int pos, int n) {
    scratch *s = e->s;
    attention task = {e,l,pos,n};
#define INPUT(w,y,d) nano_mm(e,l->w,*s->x,H,n,y,d)
    nano_project(e,l,n);
    if (l->conv) {
        tp_for(e->pool,GROUPS,1,gdp_task,&task);
    } else {
        INPUT(ik,*s->ix,IDX);
        for (int t = 0; t < n; t++) {
            size_t p = pos+t;
            f32_to_f16(l->keys+p*KV,s->qkv[t]+4096,KV);
            f32_to_f16(l->values+p*KV,s->qkv[t]+4096+KV,KV);
            layer_norm(s->ix[t],s->ix[t],l->ikn,l->ikb,IDX);
            f32_to_f16(l->index+p*IDX,s->ix[t],IDX);
        }
        if (pos+n > KEEP) {
            for (int t = 0; t < n; ++t) layer_norm(s->y[t],s->x[t],l->iqn,l->iqb,H);
            nano_mm(e,l->iq,*s->y,H,n,*s->query,512);
            INPUT(ip,*s->proj,4);
            tp_for(e->pool,n,1,index_task,&task);
        }
        tp_for(e->pool,n*16,1,mqa_task,&task);
    }
#undef INPUT
    nano_mm(e,l->out,*s->att,4096,n,*s->y,H);
}
