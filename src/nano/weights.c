#define _GNU_SOURCE
#include "internal.h"
#include <sys/mman.h>

static matrix bind_weight(asterism_engine *e, int i, const char *name, int cols, int rows, int type) {
    char key[100];
    if (i < 0) snprintf(key, sizeof(key), "%s", name);
    else snprintf(key, sizeof(key), "blk.%d.%s", i, name);
    const gguf_tensor *t = gguf_find_tensor(e->file, key);
    int stride = type == F32 ? cols*4 : type == F16 ? cols*2 : cols/32 * (type == Q8 ? 34 : 17);
    int count = type == MX ? EXP : 1;
    if (!t || t->type != (unsigned)type || t->ne[0] != (unsigned)cols ||
        (rows == 1 ? t->n_dims != 1 : (t->n_dims != (unsigned)(count > 1 ? 3 : 2) ||
         t->ne[1] != (unsigned)rows || (count > 1 && t->ne[2] != EXP))) ||
        t->nbytes < (size_t)stride * rows * count)
        asterism_die("Nano: unexpected shape, type or size of %s", key);
    return (matrix){t->data, rows, cols, type, stride};
}

#define MAT(name,c,r,t) bind_weight(e,i,name ".weight",c,r,t)
#define VEC(name,c) ((const float *)bind_weight(e,i,name,c,1,F32).p)
#define NORM(name,c) VEC(name ".weight",c)
#define HC(kind) (residual){NORM("hc_" kind "_read",3), NORM(kind "_norm",H), \
    (const float *)MAT("hc_" kind "_mix",3,3,F32).p, NORM("hc_" kind "_write",3)}

void nano_load(asterism_engine *e) {
    int i = -1;
    e->embed = MAT("token_embd",H,VOC,F16);
    e->head = MAT("output",H,VOC,Q8);
    e->read = NORM("hc_head_read",3);
    e->norm = NORM("output_norm",H);
    // M = GDP, * = sparse MQA. An optional - or E follows the attention stage.
    const char *p = "M-M-M*EMEMEM*EMEMEMEM*EMEMEMEM*EMEMEMEM*EMEMEMEM*EMEMEMEM*EMEMEM*EMEM-M-*E";
    for (i = 0; i <= LAYERS; ++i) {
        block *l = &e->layers[i];
        bool gdp = *p++ == 'M', moe = *p == 'E', dense = *p == '-';
        if (moe || dense) ++p;
        if (i < LAYERS) {
            l->attn = HC("attn");
            if (dense || moe) l->ffn = HC("ffn");
            for (int j = 0; j < 9; j++)
                if (j % 4 && (l->attn.mix[j] || (l->ffn.mix && l->ffn.mix[j])))
                    asterism_die("Nano: non-diagonal residual in block %d",i);
        } else {
            l->attn.norm = NORM("attn_norm",H);
            l->ffn.norm = NORM("ffn_norm",H);
            e->eh = MAT("nextn.eh_proj",2*H,H,Q8);
            e->enorm = NORM("nextn.enorm",H);
            e->hnorm = NORM("nextn.hnorm",H);
            e->dnorm = NORM("nextn.shared_head_norm",H);
        }
        l->q = MAT("attn_q",H,gdp ? H : 4096,Q8);
        l->k = MAT("attn_k",H,gdp ? 3*H : KV,Q8);
        l->v = MAT("attn_v",H,gdp ? 4608 : KV,Q8);
        l->out = MAT("attn_output",gdp ? 1536 : 4096,H,Q8);
        if (gdp) {
            l->gate = MAT("attn_gate",H,1536,Q8);
            l->beta = MAT("ssm_beta",H,72,F16);
            l->alpha = MAT("ssm_alpha",H,24,F16);
            l->norm = NORM("ssm_norm",1536);
            l->a = NORM("ssm_a",24);
            l->dt = VEC("ssm_dt.bias",24);
            l->conv = (const float *)MAT("ssm_conv1d",4,CHANNELS,F32).p;
            for (int j = 0; j < 4; j++) l->bank[j] = asterism_calloc(1,sizeof(recurrent));
        } else {
            l->iq = MAT("indexer.attn_q_b",H,512,F16);
            l->ik = MAT("indexer.attn_k",H,IDX,F16);
            l->ip = MAT("indexer.proj",H,4,F32);
            l->iqn = NORM("indexer.q_norm",H);
            l->iqb = VEC("indexer.q_norm.bias",H);
            l->ikn = NORM("indexer.k_norm",IDX);
            l->ikb = VEC("indexer.k_norm.bias",IDX);
            l->keys = asterism_calloc(e->ctx,KV*sizeof(uint16_t));
            l->values = asterism_calloc(e->ctx,KV*sizeof(uint16_t));
            l->index = asterism_calloc(e->ctx,IDX*sizeof(uint16_t));
        }
        if (dense) {
            l->up = MAT("ffn_up",H,12288,Q8);
            l->down = MAT("ffn_down",12288,H,Q8);
        }
        if (moe) {
            l->up = MAT("ffn_up_shexp",H,FF,Q8);
            l->down = MAT("ffn_down_shexp",FF,H,Q8);
            l->router = MAT("ffn_gate_inp",H,EXP,F32);
            l->compress = MAT("ffn_latent_down",H,LAT,F16);
            l->expand = MAT("ffn_latent_up",LAT,H,F16);
            l->experts[0] = MAT("ffn_up_exps",LAT,FF,MX);
            l->experts[1] = MAT("ffn_down_exps",FF,LAT,MX);
            l->bias = VEC("exp_probs_b.bias",EXP);
            l->pre = NORM("ffn_pre_exp_norm",H);
            l->post = NORM("ffn_routed_norm",LAT);
            if (i < LAYERS) l->shortcut = NORM("hc_moe_read",3);
        }
    }
    e->scores = asterism_calloc(tp_size(e->pool),sizeof(float)*(size_t)e->ctx);
    e->s = asterism_aligned(64,sizeof(scratch));
    madvise(e->file->map,e->file->size,MADV_NORMAL);
    // A read-only mapping keeps expert pages reclaimable, without a second 46 GiB copy.
    if (!getenv("ASTERISM_NANO_LAZY") && asterism_mem_available() > e->file->size) {
        for (size_t off = 0; off < e->file->size; off += 64u<<20) {
            size_t bytes = ASTERISM_MIN(e->file->size-off,64u<<20);
            madvise(e->file->map+off,bytes,MADV_POPULATE_READ);
            if (e->opt.weight_progress) e->opt.weight_progress(off+bytes,e->file->size);
        }
    }
}

void nano_free(asterism_engine *e) {
    for (int i = 0; i <= LAYERS; i++) {
        block *l = &e->layers[i];
        for (int j = 0; j < 4; j++) free(l->bank[j]);
        free(l->keys); free(l->values); free(l->index);
    }
    free(e->scores);
    asterism_aligned_free(e->s);
}
