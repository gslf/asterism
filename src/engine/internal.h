#ifndef ASTERISM_INTERNAL_ENG_H
#define ASTERISM_INTERNAL_ENG_H

#include "../engine_internal.h"

#include <dirent.h>
#include <fcntl.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#include <sys/utime.h>
#else
#include <sys/mman.h>
#endif
#include <sys/stat.h>
#include <time.h>
#include "../file_io.h"
#include "../gpu.h"

#include "../diag.h"
#include "../catalog.h"
#include "../util.h"

static const size_t S_FLOATS = (size_t)Q_N_DN * Q_DN_NV * Q_DN_DK * Q_DN_DV;
static const size_t CONV_FLOATS = (size_t)Q_N_DN * (Q_DN_KS - 1) * Q_DN_CONV;
static const size_t PLE_FLOATS = 9 * (size_t)Q_HCW;
#define N_ATT (Q_N_ATTN + 1)  // the model's QSA layers + the MTP layer
#define TOK_HASH0 1469598103934665603ull
static inline bool use_mtp(const asterism_engine *e) { return e->mtp.present && e->opt.spec; }

// paths.c
void eng_cache_mkdir(const char *path);
bool eng_cache_directory(char *out, size_t cap);
const char *eng_model_basename(const char *path);
const char *eng_hotlist_path(const char *opt, const char *model, uint64_t size);
int eng_build_tokenizer(asterism_engine *e);

// weights.c
void eng_load_dense(asterism_engine *e);

// experts.c
void eng_setup_embed(asterism_engine *e);
void eng_setup_experts(asterism_engine *e, uint64_t other_bytes);

// state.c
void eng_rec_alloc(q_state *q);
void eng_rec_free(q_state *q);
void eng_rec_copy(q_state *dst, const q_state *src);
void eng_state_alloc(asterism_engine *e);
void eng_state_free(asterism_engine *e);
void eng_checkpoint_save(asterism_engine *e);
int eng_last_message_start(const int32_t *prompt, int n_prompt);
int eng_last_im_start(const int32_t *prompt, int n_prompt);
void eng_mark_save(asterism_engine *e);
void eng_mark_restore(asterism_engine *e);
void eng_checkpoint_restore(asterism_engine *e);

// placement.c
double eng_placement_begin(asterism_engine *e, int k);
void eng_placement_end(asterism_engine *e, int k, double start);

// prefix.c
void eng_resume_prompt(asterism_engine *e, const int32_t *prompt, int n_prompt, gen_result *res);
void eng_psnap_free(q_psnap *s);
int eng_psnap_boundary(const asterism_engine *e, const int32_t *prompt, int n_prompt);
void eng_psnap_save(asterism_engine *e, const int32_t *prompt);

// snapshots.c
uint64_t eng_tok_hash(uint64_t h, const int32_t *t, int from, int to);
void eng_dsnap_init(asterism_engine *e);
bool eng_write_all(int fd, const void *p, size_t n);
bool eng_read_all(int fd, void *p, size_t n);
void eng_dsnap_write(asterism_engine *e, const int32_t *tok, int n, const q_state *rec, const float *x, int mtp_valid,
                     const q_psnap *kv);
void eng_dsnap_save_mark(asterism_engine *e);
q_psnap *eng_dsnap_find(asterism_engine *e, const int32_t *prompt, int n_prompt, int beyond);

// rewind.c
bool eng_user_turn(const asterism_engine *e, const int32_t *p, int n, int at);
void eng_rmark_save(asterism_engine *e, const int32_t *prompt);
const q_rmark *eng_rmark_find(const asterism_engine *e, const int32_t *prompt, int keep, int beyond);
bool eng_rmark_restore(asterism_engine *e, const int32_t *prompt, const q_rmark *m);
void eng_rmark_clear(asterism_engine *e);

// prefill.c
bool eng_prefill_prompt(asterism_engine *e, const int32_t *prompt, int n_prompt, bool read_only);
void eng_forward_tracked(asterism_engine *e, const int32_t *tok, int n, const int *rows, int nr, float *logits);
bool eng_prefill(asterism_engine *e, const int32_t *toks, int from, int to);

// generate.c
int eng_fixed_drafts(const asterism_engine *e);

#endif
