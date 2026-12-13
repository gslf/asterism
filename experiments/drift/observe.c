#include "observe.h"
#include "util.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

bool tracing;
enum { CAP = 128, WIDTH = Q_QPROJ, DELAY = 8, HSIZE = Q_DN_DK * Q_DN_DV };
static const char *task;
static int layer, step, token[CAP], gate_id;
typedef struct {
    double cos, rel;
} diff;
typedef struct {
    int count, nx, ny, eq_input, eq_output, near;
    long long groups, identical, codes, zero, equal_bytes, zero_bytes;
    double xcos, xrel, ycos, yrel;
} stats;
typedef struct {
    float x[WIDTH], y[WIDTH], scale[WIDTH / 64];
    int8_t q[WIDTH];
} previous;
enum {
    AHCD,
    AHCU,
    QKV,
    Z,
    AB,
    DN_OUT,
    QUERY,
    KV,
    INDEX,
    AT_OUT,
    MHCD,
    MHCU,
    ROUTER,
    SHGU,
    SHDOWN,
    PLEK,
    PLEV,
    RESIDUAL,
    MOE,
    GATE_A,
    GATE_M,
    EXPERT_GU,
    EXPERT_DOWN,
    FINAL_DOWN,
    FINAL_UP,
    SCREEN,
    N
};
static const char *labels[N] = {"ahc.down",   "ahc.up",     "dn.qkv",      "dn.z",      "dn.ab",       "dn.out",
                                "at.q",       "at.kv",      "at.idx",      "at.o",      "mhc.down",    "mhc.up",
                                "router",     "shared.gu",  "shared.down", "ple.key",   "ple.value",   "residual",
                                "moe.output", "ahc.gate",   "mhc.gate",    "expert.gu", "expert.down", "final.down",
                                "final.up",   "head.screen"};
static stats totals[Q_N_LAYER + 1][N];
static previous last[Q_N_LAYER + 1][N];
typedef struct {
    double res, res_change, distant, within, between, att, att_out, moe, moe_out, common, drop2, gate_a, gate_m,
        state_change;
    int overlap, identical_head, same_id, expert_count;
    int rank_hit[Q_TOPK], cold[Q_TOPK], cold_hit[Q_TOPK];
} record;
static record samples[Q_N_LAYER][CAP];
static int chosen[Q_N_LAYER][CAP][Q_TOPK], pred[Q_TOPK], absent[Q_TOPK];
static float old_res[Q_N_LAYER][DELAY][Q_HCW], before[Q_HCW];
static float old_state[Q_N_DN][Q_DN_NV][HSIZE];
static previous expert_hist[Q_N_LAYER][2][Q_TOPK][2];
static float previous_router[Q_H];

static diff compare(const float *a, const float *b, int n) {
    double aa = 0, bb = 0, ab = 0, dd = 0;
    for (int i = 0; i < n; i++) {
        double x = a[i], y = b[i];
        aa += x * x;
        bb += y * y;
        ab += x * y;
        dd += (x - y) * (x - y);
    }
    if (!isfinite(dd))
        asterism_die("nonfinite values");
    return (diff){aa && bb ? ab / sqrt(aa * bb) : dd == 0, sqrt(dd / (aa + 1e-30))};
}

static diff measure(int l, int slot, const float *x, int nx, const float *y, int ny, const asterism_act *a,
                    const previous *old, previous *save) {
    stats *m = &totals[l][slot];
    if (nx > WIDTH || (ny > WIDTH && slot != SCREEN) || (a && a->n != nx))
        asterism_die("bad shape %s", labels[slot]);
    static float logits[Q_VOCAB];
    float *out = slot == SCREEN ? logits : save->y;
    diff dx = {0};
    if (old) {
        m->count++;
        m->nx = nx;
        m->ny = ny;
        dx = compare(x, old->x, nx);
        m->xcos += dx.cos;
        m->xrel += dx.rel;
        m->eq_input += !memcmp(x, old->x, nx * sizeof(float));
        m->near += dx.rel <= 0.1;
        if (y) {
            const float *prior = slot == SCREEN ? logits : old->y;
            diff dy = compare(y, prior, ny);
            m->ycos += dy.cos;
            m->yrel += dy.rel;
            m->eq_output += !memcmp(y, prior, ny * sizeof(float));
        }
        if (a) {
            static const int8_t zeros[64] = {0};
            for (int j = 0; j < nx; j += 64) {
                int eq = !memcmp(a->q + j, old->q + j, 64);
                m->groups++;
                m->codes += eq;
                m->identical += eq && !memcmp(a->s + j / 64, old->scale + j / 64, sizeof(float));
                m->zero += !memcmp(a->q + j, zeros, 64);
            }
            int same = 0, zero = 0;
            for (int j = 0; j < nx; j++) {
                same += a->q[j] == old->q[j];
                zero += !a->q[j];
            }
            m->equal_bytes += same;
            m->zero_bytes += zero;
        }
    }
    memcpy(save->x, x, sizeof(float) * nx);
    if (y)
        memcpy(out, y, sizeof(float) * ny);
    if (a) {
        memcpy(save->q, a->q, nx);
        memcpy(save->scale, a->s, sizeof(float) * nx / 64);
    }
    return dx;
}
static diff track(int l, int slot, const float *x, int nx, const float *y, int ny, const asterism_act *a) {
    previous *p = &last[l][slot];
    return measure(l, slot, x, nx, y, ny, a, step ? p : NULL, p);
}
void start_case(const char *name) {
    task = name;
    step = -1;
    memset(totals, 0, sizeof(totals));
    memset(samples, 0, sizeof(samples));
}
void start_position(int id) {
    if (++step >= CAP)
        asterism_die("increase CAP");
    token[step] = id;
}
void start_layer(int l) {
    layer = l;
    gate_id = 0;
}
void see_matrix(asterism_engine *e, const lin *w, const float *x, const float *y) {
    int l = layer, kind = -1;
    q_layer *L = e->L + l;
#define BIND(field, k)                                                                                                 \
    if (w == &L->field)                                                                                                \
    kind = k
    BIND(ahc.down, AHCD);
    BIND(ahc.up, AHCU);
    BIND(mhc.down, MHCD);
    BIND(mhc.up, MHCU);
    BIND(dn_qkv, QKV);
    BIND(dn_z, Z);
    BIND(dn_out, DN_OUT);
    BIND(at_q, QUERY);
    BIND(at_kv, KV);
    BIND(at_idx, INDEX);
    BIND(at_o, AT_OUT);
    BIND(router, ROUTER);
    BIND(sh_gu, SHGU);
    BIND(sh_down, SHDOWN);
#undef BIND
    if (w->type == ASTERISM_T_F32 && w->f == L->dn_ab)
        kind = AB;
    if (w == &e->ple.key)
        kind = PLEK;
    if (w == &e->ple.value)
        kind = PLEV;
    if (w == &e->mixer.down) {
        kind = FINAL_DOWN;
        l = Q_N_LAYER;
    }
    if (w == &e->mixer.up) {
        kind = FINAL_UP;
        l = Q_N_LAYER;
    }
    if (w == &e->head_screen) {
        kind = SCREEN;
        l = Q_N_LAYER;
    }
    if (kind < 0) {
        if (l + 1 < Q_N_LAYER && w == &e->L[l + 1].router)
            return; // counted separately as a forecast
        asterism_die("unexpected matrix %d x %d", w->rows, w->cols);
    }
    record *r = &samples[layer][step];
    if (step && (kind == AT_OUT || kind == DN_OUT))
        r->att_out = compare(y, last[l][kind].y, w->rows).cos;
    const asterism_act *a = (w->type == ASTERISM_T_F16 || w->type == ASTERISM_T_F32) ? NULL : e->acts;
    diff dx = track(l, kind, x, w->cols, y, w->rows, a);
    if (kind == QKV || kind == QUERY)
        r->att = dx.cos;
    if (kind == ROUTER) {
        r->moe = dx.cos;
        if (l)
            r->between = compare(x, previous_router, Q_H).cos;
        memcpy(previous_router, x, sizeof(previous_router));
    }
}
void see_gate(const float *m) {
    // Diagnostic sigmoid, computed separately from the inference approximation.
    float g[Q_HCW];
    for (int i = 0; i < Q_HCW; i++)
        g[i] = 1.f / (1.f + expf(-m[i]));
    diff d = track(layer, gate_id ? GATE_M : GATE_A, g, Q_HCW, NULL, 0, NULL);
    record *r = &samples[layer][step];
    if (gate_id++)
        r->gate_m = d.rel;
    else
        r->gate_a = d.rel;
}

typedef struct {
    const float *current;
    float *saved;
    double energy[Q_DN_NV], delta[Q_DN_NV];
    int equal[Q_DN_NV];
} state_job;
static void head_task(void *ctx, int64_t begin, int64_t end, int tid) {
    state_job *j = ctx;
    for (int h = begin; h < end; h++) {
        const float *p = j->current + h * HSIZE;
        float *q = j->saved + h * HSIZE;
        if (step) {
            double norm = 0, d = 0;
#pragma omp simd reduction(+ : norm, d)
            for (int i = 0; i < HSIZE; i++) {
                double v = p[i], diff = v - q[i];
                norm += v * v;
                d += diff * diff;
            }
            j->energy[h] = norm;
            j->delta[h] = d;
            j->equal[h] = !memcmp(p, q, HSIZE * sizeof(float));
        }
        memcpy(q, p, HSIZE * sizeof(float));
    }
}
void see_state(asterism_engine *e, int li) {
    state_job j = {.current = e->st.S + li * Q_DN_NV * HSIZE, .saved = old_state[li][0]};
    tp_for(e->tp, Q_DN_NV, 1, head_task, &j);
    record *r = &samples[layer][step];
    double energy = 0, delta = 0;
    for (int i = 0; i < Q_DN_NV; i++) {
        energy += j.energy[i];
        delta += j.delta[i];
        r->identical_head += j.equal[i];
    }
    r->state_change = sqrt(delta / (energy + 1e-30));
}

static int rank_of(const int *ids, int target) {
    for (int i = 0; i < Q_TOPK; i++)
        if (ids[i] == target)
            return i;
    return -1;
}
void see_prediction(asterism_engine *e, int target, const int32_t *ids) {
    for (int i = 0; i < Q_TOPK; i++) {
        pred[i] = ids[i];
        absent[i] = !ec_is_resident(e->ec, target, ids[i]);
    }
}
void see_router(asterism_engine *e, const int32_t *ids, const float *w, float sum) {
    record *r = &samples[layer][step];
    for (int i = 0; i < Q_TOPK; i++) {
        chosen[layer][step][i] = ids[i];
        if (step)
            r->overlap += rank_of(chosen[layer][step - 1], ids[i]) >= 0;
        if (layer) {
            int ok = rank_of(ids, pred[i]) >= 0;
            r->rank_hit[i] = ok;
            r->cold[i] = absent[i];
            r->cold_hit[i] = ok && absent[i];
        }
    }
}
void see_expert(int id, const float *x, const float *mid, const float *y, const asterism_act *a,
                const asterism_act *b) {
    int i = rank_of(chosen[layer][step], id);
    int prior = step ? rank_of(chosen[layer][step - 1], id) : -1;
    if (i < 0)
        asterism_die("expert mismatch");
    previous *p = prior < 0 ? NULL : expert_hist[layer][1 - step % 2][prior];
    previous *s = expert_hist[layer][step % 2][i];
    measure(layer, EXPERT_GU, x, Q_H, mid, Q_FF, a, p, s);
    measure(layer, EXPERT_DOWN, mid, Q_FF, y, Q_H, b, p ? p + 1 : NULL, s + 1);
    samples[layer][step].expert_count++;
}
void see_residual(asterism_engine *e) {
    record *r = &samples[layer][step];
    if (gate_id != 2 || r->expert_count != Q_TOPK)
        asterism_die("invalid probe coverage");
    const float *x = e->X;
    r->same_id = step && token[step] == token[step - 1];
    if (step >= DELAY)
        r->distant = compare(x, old_res[layer][step % DELAY], Q_HCW).cos;
    memcpy(old_res[layer][step % DELAY], x, sizeof(float) * Q_HCW);
    diff d = track(layer, RESIDUAL, x, Q_HCW, NULL, 0, NULL);
    r->res = d.cos;
    r->res_change = d.rel;
    if (layer)
        r->within = compare(x, before, Q_HCW).cos;
    memcpy(before, x, sizeof(before));
    r->moe_out = track(layer, MOE, e->y, Q_H, NULL, 0, NULL).cos;
    double energy = 0, shared = 0, norm = 0, error = 0;
    for (int c = 0; c < Q_H; c++) {
        double sum = 0;
        for (int s = 0; s < Q_HC; s++) {
            double v = x[s * Q_H + c];
            energy += v * v;
            sum += v;
        }
        shared += sum * sum / Q_HC;
        double drop = e->moe_out[(Q_TOPK - 1) * Q_H + c] + e->moe_out[(Q_TOPK - 2) * Q_H + c];
        error += drop * drop;
        norm += (double)e->y[c] * e->y[c];
    }
    r->common = shared / (energy + 1e-30);
    r->drop2 = sqrt(error / (norm + 1e-30));
}
void finish_case(FILE *matrices, FILE *layers, FILE *pairs) {
    if (!ftell(matrices)) {
        fprintf(matrices,
                "task,layer,matrix,pairs,inputs,outputs,cos_input,rel_input,cos_output,rel_output,identical_input,"
                "identical_output,rel_le10,groups,equal_codes,equal_scaled,zero_groups,equal_bytes,zero_bytes\n");
        fprintf(layers, "task,layer,rank,positions,forecast_hits,absent,absent_hits\n");
        fprintf(pairs, "task,layer,position,same_token,res_cos,res_rel,res_cos_lag8,res_cos_prev_layer,att_in_cos,att_"
                       "out_cos,moe_in_cos,moe_out_cos,router_cos_prev_layer,stream_mean_energy,gate_a_rel,gate_m_rel,"
                       "overlap,drop2_rel,state_rel,heads_equal\n");
    }
    for (int l = 0; l <= Q_N_LAYER; l++) {
        for (int k = 0; k < N; k++) {
            stats *s = &totals[l][k];
            int n = s->count;
            if (!n)
                continue;
            if (k != EXPERT_GU && k != EXPERT_DOWN && n != step)
                asterism_die("missed %d %s", l, labels[k]);
            fprintf(matrices, "%s,%d,%s,%d,%d,%d,%.8f,%.8f,", task, l + 1, labels[k], n, s->nx, s->ny, s->xcos / n,
                    s->xrel / n);
            if (s->ny)
                fprintf(matrices, "%.8f,%.8f,", s->ycos / n, s->yrel / n);
            else
                fprintf(matrices, ",,");
            fprintf(matrices, "%d,%d,%d,%lld,%lld,%lld,%lld,%lld,%lld\n", s->eq_input, s->eq_output, s->near, s->groups,
                    s->codes, s->identical, s->zero, s->equal_bytes, s->zero_bytes);
        }
        if (l == Q_N_LAYER)
            break;
        int overlap = 0;
        for (int p = 1; p <= step; p++) {
            record *r = &samples[l][p];
            overlap += r->overlap;
            fprintf(pairs, "%s,%d,%d,%d,%.7g,%.7g,", task, l + 1, p + 1, r->same_id, r->res, r->res_change);
            if (p >= DELAY)
                fprintf(pairs, "%.7g", r->distant);
            fprintf(pairs, ",");
            if (l)
                fprintf(pairs, "%.7g", r->within);
            fprintf(pairs, ",%.7g,%.7g,%.7g,%.7g,", r->att, r->att_out, r->moe, r->moe_out);
            if (l)
                fprintf(pairs, "%.7g", r->between);
            fprintf(pairs, ",%.7g,%.7g,%.7g,%d,%.7g,", r->common, r->gate_a, r->gate_m, r->overlap, r->drop2);
            if (!q_is_attn(l))
                fprintf(pairs, "%.7g,%d", r->state_change, r->identical_head);
            else
                fprintf(pairs, ",");
            fputc('\n', pairs);
        }
        if (totals[l][EXPERT_GU].count != overlap || totals[l][EXPERT_DOWN].count != overlap)
            asterism_die("invalid overlap");
        if (!l)
            continue;
        for (int i = 0; i < Q_TOPK; i++) {
            int hit = 0, cold = 0, cold_hit = 0;
            for (int p = 0; p <= step; p++) {
                record *r = &samples[l][p];
                hit += r->rank_hit[i];
                cold += r->cold[i];
                cold_hit += r->cold_hit[i];
            }
            fprintf(layers, "%s,%d,%d,%d,%d,%d,%d\n", task, l + 1, i + 1, step + 1, hit, cold, cold_hit);
        }
    }
}
