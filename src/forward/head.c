// Screen the vocabulary and rescore candidates with full precision weights.
#define _GNU_SOURCE
#include "internal.h"

// exact rows of the candidates, from the file (hot rows stay in the page cache), and their logits (F16 rows)
void fwd_head_rows_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    head_job *j = ctx;
    asterism_engine *e = j->e;
    for (int64_t k = b; k < e_; k++) {
        const int r = j->cand[k];
        if (e->head.type == ASTERISM_T_F16) {
            if (e->head.h) {
                j->ex[k] = dot_f16(e->head.h + (size_t)r * Q_H, j->x, Q_H);
                continue;
            }
            uint16_t row[Q_H];
            if (asterism_pread(e->head_fd, row, sizeof(row), (off_t)(e->head_off + (uint64_t)r * sizeof(row))) != (ssize_t)sizeof(row))
                asterism_die("LM head row read failed");
            j->ex[k] = dot_f16(row, j->x, Q_H);
            continue;
        }
        const asterism_qmat *m = &e->head.q;
        const size_t qrow = (size_t)m->ngroups * m->qbytes, drow = (size_t)m->ngroups * 2;
        const uint64_t qbase = e->head_off + (uint64_t)((const uint8_t *)m->q - (const uint8_t *)&e->head_hdr);
        const uint64_t dbase = e->head_off + (uint64_t)((const uint8_t *)m->d - (const uint8_t *)&e->head_hdr);
        if (asterism_pread(e->head_fd, j->qbuf + (size_t)k * qrow, qrow, (off_t)(qbase + (uint64_t)r * qrow)) != (ssize_t)qrow ||
            asterism_pread(e->head_fd, j->dbuf + (size_t)k * m->ngroups, drow, (off_t)(dbase + (uint64_t)r * drow)) != (ssize_t)drow)
            asterism_die("LM head row read failed");
    }
}

// Rescore nearby candidates; bounded retries and a rank fallback handle ties.
#define HEAD_MARGIN 3.5f
void fwd_head_rescore(asterism_engine *e, const float *x, float *lg, q_draft_vocab *remember) {
    float mx = -INFINITY;
    for (int v = 0; v < Q_VOCAB; v++) mx = lg[v] > mx ? lg[v] : mx;
    int32_t *cand = asterism_malloc(sizeof(int32_t) * HEAD_MAX_CAND);
    int nc = 0;
    float margin = HEAD_MARGIN;
    for (int attempt = 0; attempt < 16; attempt++) {
        nc = 0;
        for (int v = 0; v < Q_VOCAB; v++) if (lg[v] >= mx - margin) {
            if (nc < HEAD_MAX_CAND) cand[nc] = v;
            nc++;
        }
        if (nc >= HEAD_MAX_CAND && margin > 1.0f) { margin *= 0.7f; continue; }
        if (nc < HEAD_MIN_CAND && margin < 64) { margin *= 1.5f; continue; }
        break;
    }
    if (nc < HEAD_MIN_CAND || nc > HEAD_MAX_CAND)
        nc = topk_f32(lg, Q_VOCAB, nc < HEAD_MIN_CAND ? HEAD_MIN_CAND : HEAD_MAX_CAND, cand);
    float *ex = asterism_malloc(sizeof(float) * nc);
    head_job j = {e, cand, NULL, NULL, x, ex};
    if (e->head.type != ASTERISM_T_F16) {
        j.qbuf = asterism_malloc((size_t)e->head.q.ngroups * e->head.q.qbytes * nc);
        j.dbuf = asterism_malloc(sizeof(uint16_t) * (size_t)e->head.q.ngroups * nc);
    }
    bool on_gpu = false;
    if (e->gpu_candidates && !e->cpu_decode_step) {
        on_gpu = gpu_gather(e->gpu_candidates, x, cand, nc, ex);
        if (!on_gpu) {
            LOGI("CUDA candidate read failed, retrying on CPU");
            gpu_close(e->gpu_candidates);
            e->gpu_candidates = NULL;
        }
    }
    if (!on_gpu) tp_for(e->tp, nc, 8, fwd_head_rows_task, &j);
    if (e->head.type != ASTERISM_T_F16) {
        asterism_qmat sub = e->head.q;
        sub.rows = nc;
        sub.q = j.qbuf;
        sub.d = j.dbuf;
        asterism_act_quantize(&e->acts[0], x, Q_H, 0, 0);
        asterism_matvec_rows(&sub, &e->acts[0], ex, 0, nc);
        free(j.qbuf);
        free(j.dbuf);
    }
    double se = 0;
    for (int k = 0; k < nc; k++) {
        const double d = ex[k] - lg[cand[k]];
        se += d * d;
    }
    const double sigma = sqrt(se / (nc ? nc : 1));
    e->head_sigma = 0.9 * e->head_sigma + 0.1 * sigma;  // diagnostics only
    // zero-mean logit noise of variance s^2 inflates exp() by e^(s^2/2) on average: remove that from the tail
    const float corr = (float)(0.5 * sigma * sigma);
    for (int v = 0; v < Q_VOCAB; v++) lg[v] -= corr;
    for (int k = 0; k < nc; k++) lg[cand[k]] = ex[k];
    e->head_rows++;
    e->head_cands += (uint64_t)nc;
    if (remember) q_draft_remember(remember, cand, nc);
    free(ex);
    free(cand);
}

static void head_project(asterism_engine *e, const lin *w, const float *x, int n, float *y) {
    if (e->gpu_head && !e->cpu_decode_step && n <= ASTERISM_GPU_BATCH) {
        if (gpu_submit(e->gpu_head, w, e->acts, x, w->cols, n) && gpu_finish(e->gpu_head, y, w->rows, n)) return;
        LOGI("CUDA projection failed, retrying on CPU");
        q_gpu_close(e);
    }
    fwd_lin_mm(e, w, x, w->cols, n, y, w->rows);
}

void q_draft_remember(q_draft_vocab *v, const int32_t *ids, int n) {
    for (int i = 0; i < n; i++) {
        const int id = ids[i];
        if (id < Q_DRAFT_BASE || id >= Q_VOCAB) continue;  // skip image markers too
        v->ring[v->next] = id;
        v->next = (v->next + 1) % Q_DRAFT_RECENT;
        if (v->count < Q_DRAFT_RECENT) v->count++;
    }
}

typedef struct { asterism_engine *e; float *scores; } draft_job;

static void draft_rows_task(void *ctx, int64_t b, int64_t end, int tid) {
    draft_job *j = ctx;
    for (int i = (int)b; i < end; i++) {
        const int row = j->e->draft_vocab->unique[i];
        asterism_matvec_rows(&j->e->head_screen.q, j->e->acts, j->scores, row, row + 1);
    }
}

// One Q4L projection for the contiguous range. Reuse its quantized activation
// for the sparse rows and keep the original token IDs throughout resampling.
int fwd_draft_screen(asterism_engine *e, const float *x, float *scores) {
    lin base = e->head_screen;
    base.rows = base.q.rows = Q_DRAFT_BASE;
    fwd_lin_mm(e, &base, x, base.cols, 1, scores, Q_VOCAB);
    for (int i = Q_DRAFT_BASE; i < Q_VOCAB; i++) scores[i] = -INFINITY;

    q_draft_vocab *v = e->draft_vocab;
    int n = 0;
    for (int i = 0; i < v->count; i++) {
        const int id = v->ring[i];
        if (!v->seen[id]) {
            v->seen[id] = true;
            v->unique[n++] = id;
        }
    }
    draft_job j = {e, scores};
    if (n) tp_for(e->tp, n, 16, draft_rows_task, &j);
    for (int i = 0; i < n; i++) v->seen[v->unique[i]] = false;
    return Q_DRAFT_BASE + n;
}

// final mixer (no other norm) of residual rows X, then the LM head on the requested rows
void q_head(asterism_engine *e, const hcw *mixer, const float *X, int n, const int *logits_rows, int n_logits, float *out_logits) {
    uint64_t t0 = diag_tsc();
    fwd_hc_in(e, mixer, n, X, e->xin, NULL);
    float *rows = e->tmp;                       // [n_logits][H]
    for (int i = 0; i < n_logits; i++) memcpy(rows + (size_t)i * Q_H, e->xin + (size_t)logits_rows[i] * Q_H, sizeof(float) * Q_H);
    if (!e->two_stage) {
        head_project(e, &e->head, rows, n_logits, out_logits);
        diag_add(DG_LM_HEAD, -1, t0, q_lin_bytes(&e->head), 2ull * n_logits * Q_VOCAB * Q_H);
        return;
    }
    const bool draft = mixer == &e->mtp.mixer;
    int screened = Q_VOCAB;
    if (draft && e->draft_vocab && n_logits == 1) screened = fwd_draft_screen(e, rows, out_logits);
    else head_project(e, &e->head_screen, rows, n_logits, out_logits);
    const uint64_t c0 = e->head_cands;
    for (int i = 0; i < n_logits; i++)
        fwd_head_rescore(e, rows + (size_t)i * Q_H, out_logits + (size_t)i * Q_VOCAB, draft ? NULL : e->draft_vocab);
    diag_add(DG_LM_HEAD, -1, t0, asterism_mat_bytes(e->head_screen.type, screened, Q_H) +
             (e->head_cands - c0) * (uint64_t)asterism_mat_bytes(e->head.type, 1, Q_H),
             2ull * n_logits * screened * Q_H);
}
