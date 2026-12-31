// Engine internals shared by engine.c and model_fwd.c.
#ifndef ASTERISM_ENGINE_INTERNAL_H
#define ASTERISM_ENGINE_INTERNAL_H

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

#include "engine.h"
#include "expert_cache.h"
#include "gguf.h"
#include "model.h"
#include "quant.h"
#include "threadpool.h"

// A weight matrix in any storage type: F16 / F32 (exact) or an ⁂ asterism quantized format.
typedef struct {
    int type, rows, cols;
    asterism_qmat q;              // quantized types
    const uint16_t *h;       // F16
    const float *f;          // F32
    int imx;                 // importance-matrix collection: entry index + 1 (0 = off)
} lin;

// Importance matrix (ASTERISM_IMATRIX=file): mean squared input of every column of every matrix, for the quantizer.
typedef struct { char name[48]; int cols; uint64_t n; double *acc; } imx_entry;

// hyper-connection (gated residual) weights around one block
typedef struct {
    const float *norm;       // (1 + w) folded, 4H
    int gpu_id;
    lin down, up;            // 320 x 4H, 4H x 320
    const float *inject;     // 4 x 4H (NULL for the final mixer)
} hcw;

typedef struct {
    hcw ahc, mhc;
    struct gpu_head *gpu_att_in, *gpu_att_out;
    bool gpu_shared;
    // Gated DeltaNet
    lin dn_qkv, dn_z, dn_out;
    const float *dn_ab;      // [96][H]: a rows, then b rows
    const float *dn_conv;    // [10240][4]
    float dn_negA[Q_DN_NV];  // -exp(A_log)
    const float *dn_dt, *dn_norm;
    // QSA attention
    lin at_q, at_kv, at_idx, at_o;
    const float *q_norm, *k_norm, *iq_norm, *ik_norm;
    // MoE
    lin router, sh_gu, sh_down;
    const float *sh_gate;
} q_layer;

typedef struct {
    bool present;
    lin key, value;
    const float *norm_key, *norm_query, *norm_conv, *conv;
    const uint8_t *table;    // FP8 rows of Q_NG_DIM bytes (mmap of the GGUF)
    uint64_t rows;
    float scale;             // per-tensor FP8 scale of the table
    int64_t mult[3];
    int64_t prime[Q_NG_HEADS], offset[Q_NG_HEADS];
} q_ple;

// MTP head: fc projections into a residual, one QSA + MoE layer, its own mixer; the LM head is shared.
typedef struct {
    bool present;
    lin fc_emb, fc_hid;
    const float *norm_emb, *norm_hid;  // (1 + w) folded: H, 4H
    hcw mixer;
    q_layer L;
} q_mtp;

#define Q_SPEC_MAX 3         // draft tokens per speculative step

// Only the auxiliary projection can skip rows. Keep the high IDs from the prompt
// and recent main-head candidates in a request-local ring, including duplicates.
enum { Q_DRAFT_BASE = 65536, Q_DRAFT_RECENT = 4096 };
typedef struct {
    int next, count;
    int32_t ring[Q_DRAFT_RECENT], unique[Q_DRAFT_RECENT];
    bool seen[Q_VOCAB];
} q_draft_vocab;

void q_draft_remember(q_draft_vocab *v, const int32_t *ids, int n);

// Recurrent and attention state of one sequence.
typedef struct {
    float *S;                // [Q_N_DN][Q_DN_NV][DK][DV] DeltaNet states
    float *conv;             // [Q_N_DN][3][Q_DN_CONV] last 3 conv inputs (oldest first)
    uint16_t *k, *v;         // [Q_N_ATTN + 1][ctx][Q_KV] f16 (the last one is the MTP layer's)
    float *ik;               // [Q_N_ATTN + 1][ctx][Q_IDX_HD] raw index keys
    float *bk;               // [Q_N_ATTN + 1][ctx/4][Q_IDX_HD] pooled block keys (normalized, roped)
    float *ple_conv;         // [9][Q_HCW] last 9 normalized PLE values (oldest first)
} q_state;

#define Q_MAX_T 512          // tokens per forward call (prefill chunk)
#define Q_PSNAP_MAX 8        // prefix snapshots: at most this many slots (opt.prefix_cache)
#define Q_PSNAP_MIN 512      // shortest opening worth saving
#define Q_PSNAP_LEN 12288    // longest opening saved (bounds the memory)
typedef struct {             // the state after the first n tokens of an earlier prompt
    int n;                   // 0: empty slot
    int32_t *tok;            // [n]
    q_state rec;             // recurrent state (S, conv, ple_conv) at position n
    float *x;                // final residual of position n - 1 (MTP input), 4H
    int mtp_valid;
    uint16_t *k, *v;         // [N_ATT][n][Q_KV]
    float *ik;               // [N_ATT][n][Q_IDX_HD]
    float *bk;               // [N_ATT][n / Q_IDX_BLOCK][Q_IDX_HD]
    uint64_t used, hits;     // LRU stamp, reuses
} q_psnap;

#define Q_DSNAP_MAX 256
typedef struct {             // a state saved on disk: the first n tokens of some prompt, by their hash
    uint64_t hash;
    int n;
    uint64_t bytes;
    int64_t used;            // file modification time: the LRU order
} q_dsnap;

#define Q_RMARK_MAX 16
typedef struct {             // the recurrent state at the start of a user message, on disk: the first n tokens by hash
    uint64_t hash;
    int n;
} q_rmark;

// the vision encoder (vision.c), its weights mapped from their own file
typedef struct {
    const float *ln1_w, *ln1_b, *qkv_b, *o_b, *ln2_w, *ln2_b, *up_b, *down_b;
    lin qkv, o, up, down;
} v_block;
typedef struct {
    gguf_file *g;
    lin patch;
    const float *patch_b, *pos;
    v_block B[V_DEPTH];
    const float *mln_w, *mln_b, *mup_b, *mdown_b;
    lin mup, mdown;
} q_vision;

// a picture of a prompt: its token run and, once read, the embeddings of those tokens
#define Q_IMG_MAX 16
typedef struct {
    uint64_t hash;           // of its file (0: free slot)
    int32_t first;           // id of its first token
    int rows, cols;          // tokens per column and per row (the patch grid is twice that)
    uint8_t *rgb;            // resized to rows x cols blocks of 32 x 32 pixels, RGB (until encoded)
    float *emb;              // [rows * cols][Q_H] (NULL until encoded)
    int pins;                // requests that still need it
    double used;
} q_image;

struct asterism_engine {
    asterism_opts opt;
    gguf_file *g;
    tokenizer *tok;
    tp_pool *tp;
    int n_layer;
    uint8_t *dense_mem;
    size_t dense_bytes;
    q_layer L[Q_N_LAYER];
    hcw mixer;
    q_ple ple;
    q_mtp mtp;
    // embeddings (rows read on demand) and LM head
    asterism_qmat embed;
    int embed_type;          // ASTERISM_T_F16 or a quantized type
    int embed_fd;
    uint64_t embed_offset;
    uint8_t *embed_hdr;
    lin head;                // exact head: in RAM, or (two-stage) only its geometry, rows read from the file
    lin head_screen;         // two-stage head: low-bit copy that scores the whole vocabulary
    struct gpu_head *gpu_head, *gpu_candidates;
    struct gpu_expert_cache *gpu_experts;
    struct asterism_gpu_route *expert_jobs;
    struct gpu_prefill *gpu_prefill;
    float *gpu_att_rows;
    uint64_t gpu_att_calls;
    uint64_t gpu_routes, cpu_routes, gpu_shared_routes;
    bool benchmark_cuda, cpu_decode_step, measuring_placement;
    struct {
        int steps;
        bool decided, prefer_cpu;
        int resident_at_decision;
        double ms[2];
    } placement[Q_SPEC_MAX + 1];
    bool two_stage;
    int head_fd;
    uint64_t head_off;       // file offset of the exact head's payload
    asterism_qhdr head_hdr;       // header of a quantized exact head (geometry for row reads)
    double head_sigma;       // running RMS error of the screen on rescored rows (sets the candidate margin)
    uint64_t head_rows, head_cands;
    // experts
    struct q_routing *inspect_routing;
    ec_cache *ec;
    bool ec_all_resident;
    int32_t pred[Q_N_LAYER + 1][Q_TOPK];  // lookahead: experts predicted for each layer at the previous one
    bool pred_valid[Q_N_LAYER + 1];
#ifdef ASTERISM_QWEN4
    uint8_t absent[Q_N_LAYER], trials[Q_N_LAYER][Q_TOPK], hits[Q_N_LAYER][Q_TOPK];
#endif
    int expert_type;
    uint64_t blob_bytes, gu_bytes;
    // sequence state
    int ctx;
    q_state st;
    int n_past;
    const gen_opts *pf_opts;  // the request being read, told of its progress (NULL: none)
    void *pf_ud;
    int pf_from, pf_total;
    int32_t *hist;
    q_state ck;              // recurrent state checkpoint (S, conv, ple_conv) taken at position ck_pos
    int ck_pos;              // -1: none
    float *ck_x;             // the final residual of position ck_pos - 1 (MTP input), 4H
    q_state cm;              // recurrent state at the start of the last message of a prompt (cm_pos): a client that
    int cm_pos;              // replaces a trailing status message resumes there (-1: none)
    float *cm_x;             // the final residual of position cm_pos - 1
    q_state snap[Q_SPEC_MAX];  // recurrent state after token t of a verify batch, for t < snap_n
    int snap_n;
    q_draft_vocab *draft_vocab; // non-NULL only during adaptive greedy decoding
    float *x_last;           // final residual (after layer 47) of position n_past - 1, 4H
    int mtp_valid;           // MTP cache slots [0, mtp_valid) are filled
    q_psnap psnap[Q_PSNAP_MAX];  // saved openings (opt.prefix_cache slots used)
    int n_psnap;
    uint64_t psnap_clock;
    uint64_t seq;            // requests so far
    int32_t *tail_tok;       // the last message of the previous prompt (engine_realign)
    int tail_at, tail_n;     // its position (-1: none) and length
    bool tail_known, tail_replaced;  // what the client did with it in its next request
    int ahead_from, ahead_to;        // tokens [from, to) read ahead while idle; from < 0: none
    uint64_t ahead_runs, ahead_hits, ahead_tokens, ahead_used;
    char state_dir[900];     // "" when states are not kept on disk
    q_dsnap dsnap[Q_DSNAP_MAX];
    int n_dsnap;
    uint64_t dsnap_saved, dsnap_loaded, dsnap_tokens;  // files written, restored, prompt tokens those restores skipped
    q_rmark rmark[Q_RMARK_MAX];  // oldest first
    int n_rmark;
    uint64_t rmark_saved, rmark_loaded, rmark_tokens;
    int tok_user, tok_tool_response;  // what opens a user message, and tool results sent as one
    uint64_t state_bytes;    // attention cache + recurrent state, for the memory report
    // scratch for one forward call
    float *X, *Xn, *xin, *y, *inj, *tmp, *tmp2, *big;
    float *X2;               // MTP residual [Q_MAX_T][4H]
    float *Xm;               // MTP input rows [Q_MAX_T][4H]
    float *ex_x, *ex_gu, *ex_d;  // routed expert batch
    float *moe_out;          // [Q_MAX_T][Q_TOPK][H] weighted expert outputs, summed in rank order
    void *eb_items;          // decode expert batch (model_fwd.c)
    float *eb_gu, *eb_d;
    asterism_act *eb_acts, *eb_xa;
    float *dn_ab, *dn_g, *dn_beta;  // DeltaNet a | b projections, decays, update strengths [Q_MAX_T][..]
    void *units;             // [Q_N_EXPERT] tokens routed to each expert (model_fwd.c)
    asterism_act *acts;           // [Q_MAX_T] activation scratch (up to 4H wide)
    float **att_scr;         // per-thread attention scratch
    int32_t (*rpos)[3];      // rope positions (t, h, w) of slots [rpos_base, rpos_base + Q_MAX_T + 3)
    int rpos_base;
    int32_t *att_sel;        // [Q_MAX_T][selected tokens] QSA selection
    int *att_nsel;
    float e4m3[256];         // FP8 decode table
    // prefill GEMM scratch
    uint8_t **gemm_tb;
    float **gemm_tmp;
    asterism_xq gemm_x;
    // importance-matrix collection (ASTERISM_IMATRIX=file)
    const char *imx_path;
    imx_entry *imx;
    int n_imx, cap_imx;
    double *imx_exp;         // [layers + MTP][512][H + FF]: experts' gate|up and down inputs
    uint64_t *imx_exp_n;     // [layers + MTP][512]
    int imx_layer;           // layer of the MoE block running
    // pictures
    q_vision *vision;        // NULL: no vision weights
    q_image img[Q_IMG_MAX];
    pthread_mutex_t img_mu;
    uint64_t img_encoded;
    double img_seconds;
    const char *state;
    double t_loaded;
    char model_name[64];
    const char *chat_template;
};

static inline bool q_cpu_screen(const asterism_engine *e) {
    return e->two_stage && e->head_screen.type == ASTERISM_T_Q4L && e->n_layer == Q_N_LAYER &&
           !e->gpu_head && !e->gpu_candidates && !e->gpu_experts && !e->imx_path;
}

// Rewind only the recurrent components. KV and index caches stay in place.
static inline void q_rewind_rec(q_state *live, q_state *saved) {
    float *p = live->S;
    live->S = saved->S; saved->S = p;
    p = live->conv;
    live->conv = saved->conv; saved->conv = p;
    p = live->ple_conv;
    live->ple_conv = saved->ple_conv; saved->ple_conv = p;
}

void q_forward(asterism_engine *e, const int32_t *tokens, int n, const int *logits_rows, int n_logits, float *out_logits);
void q_scratch_alloc(asterism_engine *e);
void q_scratch_free(asterism_engine *e);
void q_state_reset(asterism_engine *e);
// bind a GGUF tensor as a lin
bool q_bind_lin(lin *m, int type, int rows, int cols, const uint8_t *data);
uint64_t q_lin_bytes(const lin *W);
int q_imx_register(asterism_engine *e, const char *name, int cols);
void q_imx_write(asterism_engine *e);
void q_lin_mm(asterism_engine *e, const lin *W, const float *X, int ldx, int n, float *Y, int ldy);
// rope positions (t, h, w) of slots [from, to): text advances one per token, a picture's tokens sit on its grid
void q_positions(const int32_t *hist, int from, int to, int32_t (*pos)[3]);
// vision.c
bool q_vision_open(asterism_engine *e, const char *path, char *err, size_t errlen);
void q_vision_close(asterism_engine *e);
void q_image_embedding(asterism_engine *e, int p, float *out);   // the image token at hist[p]
void q_gpu_init(asterism_engine *e);
void q_gpu_close(asterism_engine *e);
void q_head(asterism_engine *e, const hcw *mixer, const float *X, int n, const int *logits_rows, int n_logits, float *out_logits);
void q_mtp_forward(asterism_engine *e, const float *X, int ldx, const int32_t *next, int n, int p0, const int *logits_rows,
                   int n_logits, float *out_logits);

#endif
