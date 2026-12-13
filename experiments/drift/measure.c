#include "observe.h"
#include "diag.h"
#include "chat.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>

static const struct {
    const char *name, *prompt;
} cases[] = {
    {"prosa", "Spiega in italiano come funziona un database relazionale e fai tre esempi di query SQL."},
    {"racconto", "Scrivi un racconto di almeno 300 parole su una violinista che trova una lettera misteriosa durante "
                 "un viaggio in treno. Comincia direttamente dalla scena."},
    {"ragionamento",
     "Una biblioteca ha 7 sale da 28 posti e 3 da 16. Il lunedi il 75% dei posti è occupato. Il martedi arrivano 18 "
     "persone in più. Spiega in dettaglio come calcolare i posti liberi, controllando il risultato con due metodi."},
    {"inglese", "Explain why the seasons are different in the northern and southern hemispheres to a curious teenager. "
                "Give an everyday analogy and explain its limits."},
    {"python", "Scrivi solo codice Python. Definisci le funzioni quadrato, cubo, quarta, quinta e sesta, una per ogni "
               "potenza di x. Usa def e return."},
    {"json", "Genera un array JSON di 9 oggetti, uno per riga, con id progressivo da 1 a 9 e campo attivo sempre true. "
             "Solo JSON."}};
enum { LIMIT = 128 };
static int ids[LIMIT], count;
static bool emit(void *ud, int id) {
    ids[count++] = id;
    return true;
}
static FILE *open_out(const char *dir, const char *name) {
    char path[2048];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "w");
    if (!f)
        asterism_die("unable to open %s", path);
    return f;
}
int main(int argc, char **argv) {
    if (argc != 3)
        asterism_die("usage: measure model.gguf new-output-directory");
    setenv("ASTERISM_CUDA", "0", 1);
    unsetenv("ASTERISM_IMATRIX");
    unsetenv("ASTERISM_DUMP_HIDDEN");
    char scores[2048], err[512];
    snprintf(scores, sizeof(scores), "%s/local.scores", argv[2]);
    asterism_opts opts;
    asterism_opts_default(&opts);
    opts.model_path = argv[1];
    opts.hotlist = scores;
    opts.ctx = 2048;
    opts.state_dir = "off";
    opts.spec = false;
    opts.prefix_cache = 0;
    opts.read_ahead = false;
    opts.ram_reserve_gb = 22;
    asterism_engine *e = engine_open(&opts, err, sizeof(err));
    if (!e)
        asterism_die("%s", err);
    if (e->gpu_head || e->gpu_experts || e->n_layer != 48 || !e->two_stage)
        asterism_die("requires CPU Q4Q8");
    FILE *mat = open_out(argv[2], "matrices.csv"), *layers = open_out(argv[2], "layers.csv"),
         *pairs = open_out(argv[2], "pairs.csv"), *seq = open_out(argv[2], "tokens.csv");
    fprintf(seq, "task,position,id\n");
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const char *name = cases[i].name;
        jw w;
        jw_init(&w);
        jw_arr(&w);
        jw_obj(&w);
        jw_kstr(&w, "role", "user");
        jw_kstr(&w, "content", cases[i].prompt);
        jw_obj_end(&w);
        jw_arr_end(&w);
        jval *msgs = json_parse(w.buf, w.len, err, sizeof(err));
        char *text = chat_render(msgs, NULL, "none", true);
        int32_t in[1024], stops[] = {engine_eos(e), engine_eot(e)};
        int n = tok_encode(e->tok, text, strlen(text), true, in, 1024);
        if (n < 1 || n >= 1024)
            asterism_die("bad length");
        free(text);
        json_free(msgs);
        jw_free(&w);
        q_state_reset(e);
        e->ck_pos = e->cm_pos = -1;
        memset(e->pred_valid, 0, sizeof(e->pred_valid));
        diag_reset();
        gen_opts g = {.max_tokens = LIMIT, .stop_ids = stops, .n_stop = 2};
        sampler_default(&g.sp);
        g.sp.temperature = 0;
        g.sp.seed = 123;
        count = 0;
        start_case(name);
        gen_result res;
        if (engine_generate(e, in, n, &g, emit, NULL, &res) || res.cached_tokens || res.drafted || count < 2)
            asterism_die("unexpected generation state");
        // Run the last emitted token too if generation stopped at the length limit.
        if (e->n_past == n + count - 1) {
            float *lg = asterism_malloc(Q_VOCAB * sizeof(float));
            int row = 0;
            q_forward(e, ids + count - 1, 1, &row, 1, lg);
            free(lg);
        }
        if (e->n_past != n + count || g_diag.phase_tokens[PH_DECODE] != (unsigned)(count - (count == LIMIT)))
            asterism_die("unexpected state length");
        for (int p = 0; p < count; p++)
            fprintf(seq, "%s,%d,%d\n", name, p + 1, ids[p]);
        finish_case(mat, layers, pairs);
        fflush(NULL);
        fprintf(stderr, "%s: %d prompt, %d generated, %s\n", name, n, count, res.finish_reason);
    }
    fclose(mat);
    fclose(layers);
    fclose(pairs);
    fclose(seq);
    engine_close(e);
}
