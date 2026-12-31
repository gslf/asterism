// Q8_0 and MXFP4 tiles for the native CPU worker. Decode each block once
// for all tokens visiting the same expert, including speculative positions.
#include "internal.h"
#include "../quant/dot.h"

static void quantize(activation *a, const float *x, int cols) {
    for (int j = 0; j < cols; j += 32) {
        __m256 v[4], m = _mm256_setzero_ps();
        for (int k = 0; k < 4; k++) {
            v[k] = _mm256_loadu_ps(x+j+8*k);
            m = _mm256_max_ps(m, _mm256_andnot_ps(_mm256_set1_ps(-0.f),v[k]));
        }
        __m128 u = _mm_max_ps(_mm256_castps256_ps128(m), _mm256_extractf128_ps(m,1));
        u = _mm_max_ps(u, _mm_movehl_ps(u,u));
        u = _mm_max_ss(u, _mm_shuffle_ps(u,u,1));
        float d = _mm_cvtss_f32(u) / 127.f;
        a->scale[j/32] = _cvtsh_ss(_cvtss_sh(d,0));
        __m256 inv = _mm256_set1_ps(d ? 1.f/d : 0);
        __m256i r[4];
        for (int k = 0; k < 4; k++) r[k] = _mm256_cvtps_epi32(_mm256_mul_ps(v[k],inv));
        __m256i bytes = _mm256_packs_epi16(_mm256_packs_epi32(r[0],r[1]),_mm256_packs_epi32(r[2],r[3]));
        _mm256_storeu_si256((__m256i *)(a->q+j),_mm256_permutevar8x32_epi32(bytes,_mm256_setr_epi32(0,4,1,5,2,6,3,7)));
    }
}

typedef struct {
    matrix w;
    const float *x;
    int n, dx;
    const activation *a[B];
    float *y[B];
} tile;

static inline float half(const uint8_t *p) {
    uint16_t u;
    memcpy(&u,p,2);
    return _cvtsh_ss(u);
}

static inline float microscale(uint8_t exp) {
    // The integer LUT represents twice the E2M1 value.
    uint32_t bits = exp < 2 ? 0x00200000u << exp : (uint32_t)(exp-1) << 23;
    float f;
    memcpy(&f,&bits,4);
    return f;
}

static inline __m256i unpack(const uint8_t *p) {
    const __m128i lut = _mm_setr_epi8(0,1,2,3,4,6,8,12,0,-1,-2,-3,-4,-6,-8,-12);
    __m128i x = _mm_loadu_si128((const __m128i *)p);
    __m256i n = _mm256_set_m128i(_mm_srli_epi16(x,4),x);
    return _mm256_shuffle_epi8(_mm256_broadcastsi128_si256(lut),_mm256_and_si256(n,_mm256_set1_epi8(15)));
}

static inline __attribute__((always_inline)) void quant_rows(tile *t, int lo, int hi, int n, bool mx) {
    const int blocks = t->w.cols/32;
    const uint8_t *p = t->w.p + (size_t)lo*t->w.stride;
    for (int i = lo; i < hi; i++) {
        __m256 s[B];
        for (int j = 0; j < n; j++) s[j] = _mm256_setzero_ps();
        for (int b = 0; b < blocks; b++, p += mx ? 17 : 34) {
            __m256i w = mx ? unpack(p+1) : _mm256_loadu_si256((const __m256i *)(p+2));
            const float scale = mx ? microscale(*p) : half(p);
            for (int j = 0; j < n; j++) {
                const activation *a = t->a[j];
                __m256i q = _mm256_loadu_si256((const __m256i *)(a->q+32*b));
                __m256i dot = dot_u8s8(_mm256_setzero_si256(),_mm256_abs_epi8(w),_mm256_sign_epi8(q,w));
                s[j] = _mm256_fmadd_ps(_mm256_cvtepi32_ps(dot),_mm256_set1_ps(a->scale[b]*scale),s[j]);
            }
        }
        for (int j = 0; j < n; j++) t->y[j][i] = hsum256_ps(s[j]);
    }
}

static inline __attribute__((always_inline)) void float_rows(tile *t, int lo, int hi, int n) {
    for (int i = lo; i < hi; i++) {
        const uint8_t *w = t->w.p + (size_t)i*t->w.stride;
        __m256 s[B] = {0};
        for (int k = 0; k < t->w.cols; k += 8) {
            __m256 f = t->w.type == F16 ?
                _mm256_cvtph_ps(_mm_loadu_si128((const __m128i *)(w+2*k))) : _mm256_loadu_ps((const float *)w+k);
            for (int j = 0; j < n; j++)
                s[j] = _mm256_fmadd_ps(f,_mm256_loadu_ps(t->x+j*t->dx+k),s[j]);
        }
        for (int j = 0; j < n; j++) t->y[j][i] = hsum256_ps(s[j]);
    }
}

static void rows(void *ctx, int64_t lo, int64_t hi, int tid) {
    tile *t = ctx;
    if (t->w.type == Q8 || t->w.type == MX) {
        // Constant tile widths let the compiler keep accumulators in registers.
        if (t->n == 1) {
            if (t->w.type == MX) quant_rows(t,lo,hi,1,true);
            else quant_rows(t,lo,hi,1,false);
        } else if (t->n == 2) {
            if (t->w.type == MX) quant_rows(t,lo,hi,2,true);
            else quant_rows(t,lo,hi,2,false);
        } else if (t->n == 3 && t->w.type == Q8) quant_rows(t,lo,hi,3,false);
        else if (t->n == 4 && t->w.type == Q8) quant_rows(t,lo,hi,4,false);
        else if (t->n == B && t->w.type == Q8) quant_rows(t,lo,hi,B,false);
        else quant_rows(t,lo,hi,t->n,t->w.type == MX);
        return;
    }
    if (t->n == 1) float_rows(t,lo,hi,1);
    else if (t->n == 2) float_rows(t,lo,hi,2);
    else float_rows(t,lo,hi,t->n);
}

// Apply the exact activation before returning the tile to the shared queue.
// Its output is already in L1 and the main thread avoids a serial tanhf pass.
static void squared_relu(void *ctx, int64_t lo, int64_t hi, int tid) {
    tile *t = ctx;
    rows(ctx,lo,hi,tid);
    for (int j = 0; j < t->n; ++j) {
        float *y = t->y[j];
        for (int k = lo; k < hi; k++) {
            float z = y[k] > 0 ? 16.f*tanhf(y[k]/16.f) : 0;
            y[k] = z*z;
        }
    }
}

static void project(asterism_engine *e, matrix w, const float *x, int dx, int n, float *y, int dy, tp_fn kernel) {
    e->linear_bytes += (size_t)w.stride*w.rows;
    tile t = {.w=w,.x=x,.n=n,.dx=dx};
    for (int i = 0; i < n; ++i) {
        t.y[i] = y+i*dy;
        if (w.type == Q8) {
            t.a[i] = e->s->acts+i;
            quantize(e->s->acts+i, x+i*dx,w.cols);
        }
    }
    if (w.rows <= 8) rows(&t,0,w.rows,0);
    else tp_for(e->pool,w.rows,w.rows >= 2048 ? 32 : w.rows >= 256 ? 8 : 2,kernel,&t);
}

void nano_mm(asterism_engine *e, matrix w, const float *x, int dx, int n, float *y, int dy) {
    project(e,w,x,dx,n,y,dy,rows);
}

void nano_shared(asterism_engine *e, block *l, int n) {
    scratch *s = e->s;
    project(e,l->up,*s->x,H,n,*s->work,12288,squared_relu);
    nano_mm(e,l->down,*s->work,12288,n,*s->y,H);
}

// Keep Q, K, V and gate jobs in a shared queue. The final short tile of
// each matrix no longer stalls the other cores at a projection boundary.
typedef struct { tile tiles[6]; int count; } projection;

static void projection_task(void *ctx, int64_t lo, int64_t hi, int tid) {
    projection *p = ctx;
    for (int i = 0; i < p->count; ++i) {
        tile *t = p->tiles+i;
        int n = t->w.rows;
        if (lo < n) rows(t,lo,ASTERISM_MIN(hi,n),tid);
        if (hi <= n) return;
        lo = ASTERISM_MAX(0,lo-n);
        hi -= n;
    }
}

void nano_project(asterism_engine *e, block *l, int n) {
    scratch *s = e->s;
    projection p = {.count = l->conv ? 6 : 3};
    matrix matrices[] = {l->q,l->k,l->v,l->gate,l->alpha,l->beta};
    int total = 0;
    for (int j = 0; j < n; ++j) quantize(s->acts+j,s->x[j],H);
    for (int i = 0; i < p.count; i++) {
        tile *t = p.tiles+i;
        t->w = matrices[i];
        t->x = *s->x;
        t->dx = H;
        t->n = n;
        for (int j = 0; j < n; ++j) {
            t->a[j] = s->acts+j;
            t->y[j] = i < 3 ? s->qkv[j]+total : i == 3 ? s->gate[j] : s->control[j]+(i==5 ? 24 : 0);
        }
        e->linear_bytes += (size_t)t->w.rows*t->w.stride;
        total += t->w.rows;
    }
    tp_for(e->pool,total,32,projection_task,&p);
}

int nano_propose(asterism_engine *e, const float *hidden, float *margin) {
    // Use common pieces plus rare names, numbers and code recently seen in
    // this sequence. The quantized activation remains hot from the first pass.
    matrix w = e->head;
    if (!e->opt.exact_head) w.rows = 32768;
    nano_mm(e,w,hidden,H,1,e->logits,VOC);
    int best = argmax_f32(e->logits,w.rows);
    float runner = -INFINITY;
    if (margin) {
        float max = e->logits[best];
        e->logits[best] = -INFINITY;
        runner = e->logits[argmax_f32(e->logits,w.rows)];
        e->logits[best] = max;
    }
    tile t = {.w=e->head,.a={e->s->acts},.y={e->logits},.n=1};
    for (int i = ASTERISM_MAX(0,e->past-256); i < e->past; ++i) {
        int id = e->history[i];
        if (id < w.rows) continue;
        e->linear_bytes += w.stride;
        quant_rows(&t,id,id+1,1,false);
        if (e->logits[id] > e->logits[best]) {
            runner = e->logits[best];
            best = id;
        } else if (id != best && e->logits[id] > runner) runner = e->logits[id];
    }
    if (margin) *margin = e->logits[best]-runner;
    return best;
}

static void routed_rows(void *ctx, int64_t lo, int64_t hi, int tid) {
    tile *tiles = ctx;
    int stride = tiles[0].w.rows;
    while (lo < hi) {
        int i = lo/stride, base = i*stride;
        int end = ASTERISM_MIN(hi,base+stride);
        rows(&tiles[i],lo-base,end-base,tid);
        lo = end;
    }
}

static void prepare_down(void *ctx, int64_t lo, int64_t hi, int tid) {
    scratch *s = ctx;
    for (int i = lo; i < hi; i++) {
        float *x = s->middle[i/SEL][i%SEL];
        for (int k = 0; k < FF; k += 8) {
            __m256 a = _mm256_max_ps(_mm256_setzero_ps(),_mm256_loadu_ps(x+k));
            __m256 z = exp256_ps(_mm256_mul_ps(a,_mm256_set1_ps(-0.125f)));
            __m256 one = _mm256_set1_ps(1);
            a = _mm256_mul_ps(_mm256_set1_ps(16),_mm256_div_ps(_mm256_sub_ps(one,z),_mm256_add_ps(one,z)));
            _mm256_storeu_ps(x+k,_mm256_mul_ps(a,a));
        }
        quantize(s->acts+i,x,FF);
    }
}

void nano_experts(asterism_engine *e, block *l, int n) {
    scratch *s = e->s;
    for (int i = 0; i < n; i++) quantize(s->acts+i,s->latent[i],LAT);
    for (int pass = 0; pass < 2; pass++) {
        tile tiles[B*SEL];
        int map[EXP], count = 0;
        memset(map,-1,sizeof(map));
        matrix w = l->experts[pass];
        for (int i = 0; i < n; i++) for (int k = 0; k < SEL; k++) {
            int id = s->ids[i][k];
            if (map[id] < 0) {
                map[id] = count;
                tile *t = tiles+count++;
                t->w = w;
                t->w.p += (size_t)id*w.rows*w.stride;
                t->n = 0;
            }
            tile *t = tiles + map[id];
            t->a[t->n] = s->acts + (pass ? i*SEL+k : i);
            t->y[t->n++] = pass ? s->expert[i][k] : s->middle[i][k];
        }
        size_t bytes = (size_t)w.rows*w.stride;
        e->routed_bytes += count*bytes;
        e->routed_saved += (n*SEL-count)*bytes;
        tp_for(e->pool,count*w.rows,pass ? 32 : 64,routed_rows,tiles);
        if (!pass) tp_for(e->pool,n*SEL,1,prepare_down,s);
    }
    for (int i = 0; i < n; ++i) {
        memset(s->out[i],0,LAT*sizeof(float));
        for (int k = 0; k < SEL; k++)
            for (int j = 0; j < LAT; ++j) s->out[i][j] += s->weights[i][k]*s->expert[i][k][j];
    }
}
