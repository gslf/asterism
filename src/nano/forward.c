#include "internal.h"
#include "../forward/vector.h"

static void embedding(asterism_engine *e, int id, float *x) {
    if ((unsigned)id >= VOC) asterism_die("invalid Nano token %d",id);
    const uint16_t *src = (const uint16_t *)e->embed.p+(size_t)id*H;
    for (int j = 0; j < H; j += 8)
        _mm256_storeu_ps(x+j,_mm256_cvtph_ps(_mm_loadu_si128((const __m128i *)(src+j))));
}

static void read_streams(scratch *s, int n, const float *w, const float *norm, float out[][H]) {
    for (int t = 0; t < n; t++) {
        const float (*a)[H] = s->streams[t];
        for (int j = 0; j < H; j++) out[t][j] = w[0]*a[0][j]+w[1]*a[1][j]+w[2]*a[2][j];
        rmsnorm(out[t],out[t],norm,H);
    }
}

static void write_streams(scratch *s, int n, residual r) {
    // The pinned converter materializes a diagonal 3x3 residual discount.
    for (int t = 0; t < n; t++)
        for (int k = 0; k < 3; k++)
            for (int j = 0; j < H; j++)
                s->streams[t][k][j] = r.mix[4*k]*s->streams[t][k][j]+r.write[k]*s->y[t][j];
}

static void feed_forward(asterism_engine *e, block *l, int n) {
    scratch *s = e->s;
    double start = asterism_now();
    nano_shared(e,l,n);
    e->elapsed[1] += asterism_now()-start;
    if (!l->router.p) return;

    start = asterism_now();
    nano_mm(e,l->router,*s->route,H,n,*s->probs,EXP);
    nano_mm(e,l->compress,*s->route,H,n,*s->latent,LAT);
    for (int i = 0; i < n; ++i) {
        float score[EXP], sum = 0;
        for (int j = 0; j < EXP; ++j) {
            s->probs[i][j] = sigmoidf(s->probs[i][j]);
            score[j] = s->probs[i][j]+l->bias[j];
        }
        topk_f32(score,EXP,SEL,s->ids[i]);
        for (int k = 0; k < SEL; ++k) sum += s->probs[i][s->ids[i][k]];
        for (int k = 0; k < SEL; ++k) s->weights[i][k] = 3.16f*s->probs[i][s->ids[i][k]]/fmaxf(sum,1e-4f);
    }
    if (e->routing && l != e->layers+LAYERS) {
        int j = e->routing->layers++;
        memcpy(e->routing->ids[j],s->ids[n-1],sizeof(s->ids[0]));
        memcpy(e->routing->weights[j],s->weights[n-1],sizeof(s->weights[0]));
    }
    e->elapsed[2] += asterism_now()-start;
    start = asterism_now();
    nano_experts(e,l,n);
    e->elapsed[3] += asterism_now()-start;
    start = asterism_now();
    for (int i = 0; i < n; ++i) rmsnorm(s->out[i],s->out[i],l->post,LAT);
    nano_mm(e,l->expand,*s->out,LAT,n,*s->x,H);
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < H; j++) s->y[i][j] += s->x[i][j];
    e->elapsed[2] += asterism_now()-start;
}

void nano_forward(asterism_engine *e, int pos, const int32_t *ids, int n, float *hidden) {
    scratch *s = e->s;
    if (e->routing) e->routing->layers = 0;
    for (int i = 0; i < n; ++i) {
        embedding(e,ids[i],s->streams[i][0]);
        for (int k = 1; k < 3; k++) memcpy(s->streams[i][k],s->streams[i][0],sizeof(float)*H);
    }
    for (int i = 0; i < LAYERS; ++i) {
        block *l = &e->layers[i];
        double start = asterism_now();
        read_streams(s,n,l->attn.read,l->attn.norm,s->x);
        // Routed experts see the shortcut before attention writes the residual.
        if (l->shortcut) read_streams(s,n,l->shortcut,l->pre,s->route);
        nano_attention(e,l,pos,n);
        write_streams(s,n,l->attn);
        e->elapsed[0] += asterism_now()-start;
        if (l->up.p) {
            read_streams(s,n,l->ffn.read,l->ffn.norm,s->x);
            feed_forward(e,l,n);
            write_streams(s,n,l->ffn);
        }
    }
    read_streams(s,n,e->read,e->norm,(float (*)[H])hidden);
}

void nano_draft(asterism_engine *e, int pos, const int32_t *ids, int n, const float *hidden, float *out) {
    scratch *s = e->s;
    block *l = e->layers+LAYERS;
    for (int t = 0; t < n; ++t) {
        embedding(e,ids[t],s->work[t]);
        rmsnorm(s->work[t],s->work[t],e->enorm,H);
        rmsnorm(s->work[t]+H,hidden+t*H,e->hnorm,H);
    }
    nano_mm(e,e->eh,*s->work,12288,n,s->streams[0][0],3*H);
    for (int t = 0; t < n; t++) rmsnorm(s->x[t],s->streams[t][0],l->attn.norm,H);
    nano_attention(e,l,pos,n);
    for (int t = 0; t < n; t++) {
        float *a = s->streams[t][0];
        rmsnorm(s->route[t],a,l->pre,H);
        for (int j = 0; j < H; j++) a[j] += s->y[t][j];
        rmsnorm(s->x[t],a,l->ffn.norm,H);
    }
    feed_forward(e,l,n);
    float *a = s->streams[n-1][0];
    for (int j = 0; j < H; j++) a[j] += s->y[n-1][j];
    rmsnorm(out,a,e->dnorm,H);
}
