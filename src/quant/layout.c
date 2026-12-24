// Matrix sizes, type names and validated views into packed weights.
#include "internal.h"

int asterism_qtype_bits(int type) {
    switch (type) {
    case ASTERISM_T_Q2L: return 2;
    case ASTERISM_T_Q3L: return 3;
    case ASTERISM_T_Q3P: return 3;
    case ASTERISM_T_Q4L: return 4;
    case ASTERISM_T_Q4N: return 4;
    case ASTERISM_T_Q8G: return 8;
    default: return 0;
    }
}

size_t asterism_qtype_group_bytes(int type) { return type == ASTERISM_T_Q3P ? 16 : (size_t)asterism_qtype_bits(type) * ASTERISM_GROUP / 8; }

size_t asterism_qmat_bytes(int type, int rows, int cols) {
    size_t ng = (size_t)cols / ASTERISM_GROUP;
    size_t n = sizeof(asterism_qhdr) + (size_t)rows * ng * asterism_qtype_group_bytes(type) + (size_t)rows * ng * 2;
    if (type == ASTERISM_T_Q3P) n += (size_t)rows * ng * 8;
    if (type == ASTERISM_T_Q4N) n += (size_t)rows * ng * 2;  // 4 e4m3 scales per group instead of one fp16
    return ASTERISM_ALIGN_UP(n, 64);
}

size_t asterism_mat_bytes(int type, int rows, int cols) {
    if (type == ASTERISM_T_F32) return (size_t)rows * cols * 4;
    if (type == ASTERISM_T_F16 || type == ASTERISM_T_BF16) return (size_t)rows * cols * 2;
    if (type == ASTERISM_T_FP8) return (size_t)rows * cols;
    return asterism_qmat_bytes(type, rows, cols);
}

const char *asterism_qtype_name(int type) {
    switch (type) {
    case ASTERISM_T_F32: return "F32";
    case ASTERISM_T_F16: return "F16";
    case ASTERISM_T_BF16: return "BF16";
    case ASTERISM_T_Q2L: return "Q2L";
    case ASTERISM_T_Q3L: return "Q3L";
    case ASTERISM_T_Q4L: return "Q4L";
    case ASTERISM_T_Q8G: return "Q8G";
    case ASTERISM_T_Q3P: return "Q3P";
    case ASTERISM_T_Q4N: return "Q4N";
    case ASTERISM_T_FP8: return "FP8";
    case ASTERISM_T_EXPERTS: return "EXPERTS";
    default: return "?";
    }
}

int asterism_qtype_from_name(const char *s) {
    static const int all[] = {ASTERISM_T_F32, ASTERISM_T_F16, ASTERISM_T_BF16, ASTERISM_T_Q2L, ASTERISM_T_Q3L, ASTERISM_T_Q4L, ASTERISM_T_Q8G, ASTERISM_T_Q3P, ASTERISM_T_Q4N};
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++)
        if (!strcasecmp(s, asterism_qtype_name(all[i]))) return all[i];
    return -1;
}

bool asterism_qmat_view(asterism_qmat *m, const void *payload) {
    const asterism_qhdr *h = payload;
    if (h->magic != QMAGIC) return false;
    memset(m, 0, sizeof(*m));
    m->type = h->type;
    m->bits = h->bits;
    m->rows = (int)h->rows;
    m->cols = (int)h->cols;
    m->ngroups = m->cols / ASTERISM_GROUP;
    m->rot_block = h->rot_block;
    m->rot_seed = h->rot_seed;
    m->lut = h->lut;
    m->qbytes = asterism_qtype_group_bytes(m->type);
    m->q = (const uint8_t *)payload + sizeof(asterism_qhdr);
    m->d = (const uint16_t *)(m->q + (size_t)m->rows * m->ngroups * m->qbytes);
    if (m->type == ASTERISM_T_Q3P) m->f = (const uint8_t *)(m->d + (size_t)m->rows * m->ngroups);
    if (m->type == ASTERISM_T_Q4N) {
        m->s8 = (const uint8_t *)m->d;
        m->d = NULL;
        memcpy(&m->gscale, h->pad2, sizeof(float));
    }
    return true;
}

size_t asterism_q3p_coarse_bytes(int rows, int cols) { return (size_t)rows * (cols / ASTERISM_GROUP) * 18; }
size_t asterism_q3p_fine_bytes(int rows, int cols) { return (size_t)rows * (cols / ASTERISM_GROUP) * 8; }

void asterism_qmat_view_q3p(asterism_qmat *m, const void *hdr, const uint8_t *coarse, const uint8_t *fine) {
    const asterism_qhdr *h = hdr;
    memset(m, 0, sizeof(*m));
    m->type = ASTERISM_T_Q3P;
    m->bits = 3;
    m->rows = (int)h->rows;
    m->cols = (int)h->cols;
    m->ngroups = m->cols / ASTERISM_GROUP;
    m->rot_block = h->rot_block;
    m->rot_seed = h->rot_seed;
    m->lut = h->lut;
    m->qbytes = 16;
    m->q = coarse;
    m->d = (const uint16_t *)(coarse + (size_t)m->rows * m->ngroups * 16);
    m->f = fine;
    m->coarse = fine == NULL;
}
