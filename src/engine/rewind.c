// Save recurrent state at message boundaries to resume an edited conversation.
#define _GNU_SOURCE
#include "internal.h"

// At the start of every user message the recurrent state is also kept in a file of its own (its size does not grow
// with the conversation). The attention entries before that point stay in the live cache, which is positional; so
// editing an earlier message, or opening a branch before it, resumes there instead of reading the conversation
// again, while the cache still holds that conversation. The files are deleted when the engine starts and stops.
#define RMARK_MAGIC 0x314b52414d545341ull  // "ASTMARK1"

typedef struct {
    uint64_t magic, model_size, s_floats, conv_floats, ple_floats;
    uint32_t n, hcw;
    int32_t mtp_valid;
} rmark_head;

static void rmark_path(const asterism_engine *e, const q_rmark *m, char *out, size_t cap) {
    snprintf(out, cap, "%s/%016llx-%d.mark", e->state_dir, (unsigned long long)m->hash, m->n);
}

// a user message opens at p[at], not tool results (sent as a user message too)
bool eng_user_turn(const asterism_engine *e, const int32_t *p, int n, int at) {
    if (at < 0 || at + 2 >= n || p[at] != Q_IM_START || p[at + 1] != e->tok_user) return false;
    for (int i = at + 2; i < n && i < at + 5; i++)
        if (p[i] == e->tok_tool_response) return false;
    return true;
}

// the state the engine holds now, the first n_past tokens of prompt
void eng_rmark_save(asterism_engine *e, const int32_t *prompt) {
    const int n = e->n_past;
    if (!e->state_dir[0] || n < Q_PSNAP_MIN || (use_mtp(e) && e->mtp_valid != n - 1)) return;
    const q_rmark m = {.hash = eng_tok_hash(TOK_HASH0, prompt, 0, n), .n = n};
    for (int i = 0; i < e->n_rmark; i++)
        if (e->rmark[i].hash == m.hash && e->rmark[i].n == n) return;
    char path[1024];
    if (e->n_rmark == Q_RMARK_MAX) {
        rmark_path(e, &e->rmark[0], path, sizeof(path));
        unlink(path);
        memmove(e->rmark, e->rmark + 1, sizeof(q_rmark) * (Q_RMARK_MAX - 1));
        e->n_rmark--;
    }
    rmark_path(e, &m, path, sizeof(path));
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | ASTERISM_BINARY, 0644);
    if (fd < 0) return;
    const rmark_head h = {RMARK_MAGIC, e->g->size, S_FLOATS, CONV_FLOATS, PLE_FLOATS, (uint32_t)n, Q_HCW, e->mtp_valid};
    const bool ok = eng_write_all(fd, &h, sizeof(h)) && eng_write_all(fd, prompt, sizeof(int32_t) * (size_t)n) &&
                    eng_write_all(fd, e->x_last, sizeof(float) * Q_HCW) && eng_write_all(fd, e->st.S, S_FLOATS * 4) &&
                    eng_write_all(fd, e->st.conv, CONV_FLOATS * 4) && eng_write_all(fd, e->st.ple_conv, PLE_FLOATS * 4);
    close(fd);
    if (!ok) { unlink(path); return; }
    e->rmark[e->n_rmark++] = m;
    e->rmark_saved++;
}

// The furthest resume point inside the first `keep` tokens of the prompt (those the attention cache holds for it),
// beyond `beyond`.
const q_rmark *eng_rmark_find(const asterism_engine *e, const int32_t *prompt, int keep, int beyond) {
    const q_rmark *best = NULL;
    for (int i = 0; i < e->n_rmark; i++) {
        const q_rmark *m = &e->rmark[i];
        if (m->n <= beyond || m->n >= keep || (best && m->n <= best->n)) continue;
        if (use_mtp(e) && e->mtp_valid < m->n - 1) continue;  // the MTP cache does not reach it
        if (eng_tok_hash(TOK_HASH0, prompt, 0, m->n) == m->hash) best = m;
    }
    return best;
}

bool eng_rmark_restore(asterism_engine *e, const int32_t *prompt, const q_rmark *m) {
    const double t0 = asterism_now();
    char path[1024];
    rmark_path(e, m, path, sizeof(path));
    const int fd = open(path, O_RDONLY | ASTERISM_BINARY);
    if (fd < 0) return false;
    rmark_head h = {0};
    const rmark_head want = {RMARK_MAGIC, e->g->size, S_FLOATS, CONV_FLOATS, PLE_FLOATS, (uint32_t)m->n, Q_HCW, 0};
    int32_t *tok = asterism_malloc(sizeof(int32_t) * (size_t)m->n);
    // the live state is overwritten only once the tokens matched; a later failure leaves it to be replaced
    bool ok = eng_read_all(fd, &h, sizeof(h)) && !memcmp(&h, &want, offsetof(rmark_head, mtp_valid)) &&
              eng_read_all(fd, tok, sizeof(int32_t) * (size_t)m->n) && !memcmp(tok, prompt, sizeof(int32_t) * (size_t)m->n);
    ok = ok && eng_read_all(fd, e->x_last, sizeof(float) * Q_HCW) && eng_read_all(fd, e->st.S, S_FLOATS * 4) &&
         eng_read_all(fd, e->st.conv, CONV_FLOATS * 4) && eng_read_all(fd, e->st.ple_conv, PLE_FLOATS * 4);
    close(fd);
    free(tok);
    if (!ok) return false;
    e->n_past = m->n;
    if (e->mtp_valid > m->n - 1) e->mtp_valid = m->n - 1;
    if (e->ck_pos > m->n) e->ck_pos = -1;   // they belong to the part about to be replaced
    if (e->cm_pos > m->n) e->cm_pos = -1;
    e->rmark_loaded++;
    e->rmark_tokens += (uint64_t)m->n;
    LOGI("resumed at a user message: %d tokens, %.2f s", m->n, asterism_now() - t0);
    return true;
}

void eng_rmark_clear(asterism_engine *e) {
    char path[1024];
    for (int i = 0; i < e->n_rmark; i++) {
        rmark_path(e, &e->rmark[i], path, sizeof(path));
        unlink(path);
    }
    e->n_rmark = 0;
}
