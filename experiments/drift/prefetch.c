// CPU A/B benchmark on separate prompts. Same model, MTP active.
// Only the forecast for the following layer is truncated, never the actual top-10.
#include "engine_internal.h"
#include "diag.h"
#include "chat.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

int forecast_limit;
static const struct {
    const char *name, *prompt;
} cases[] = {{"spiegazione", "Spiega a un principiante perché il cielo è azzurro di giorno e tende al rosso al "
                             "tramonto. Usa esempi quotidiani."},
             {"dialogo", "Scrivi una scena di almeno 200 parole in cui due amici alla stazione dei treni decidono "
                         "all'ultimo minuto di cambiare meta."},
             {"piano", "Lavoro da casa e passo molto tempo in riunione. Proponimi un piano dettagliato per organizzare "
                       "il tempo e trovare momenti di concentrazione senza ignorare i colleghi."},
             {"codice", "Scrivi in Python una funzione che legga un file CSV di misurazioni orarie, ignori le righe "
                        "non valide e restituisca per ciascun giorno il valore medio. Spiega la strategia."}};
enum { LIMIT = 64 };
static int ids[LIMIT], count;
static bool emit(void *ud, int id) {
    ids[count++] = id;
    return true;
}

int main(int argc, char **argv) {
    if (argc != 5)
        asterism_die("usage: prefetch model.gguf temporary-scores-file limit repeat");
    forecast_limit = atoi(argv[3]);
    if (forecast_limit != 5 && forecast_limit != Q_TOPK)
        asterism_die("expected 5 or 10");
    int rep = atoi(argv[4]);
    setenv("ASTERISM_CUDA", "0", 1);
    unsetenv("ASTERISM_IMATRIX");
    unsetenv("ASTERISM_DUMP_HIDDEN");
    char err[512];
    asterism_opts opts;
    asterism_opts_default(&opts);
    opts.model_path = argv[1];
    opts.hotlist = argv[2];
    opts.ctx = 2048;
    opts.state_dir = "off";
    opts.prefix_cache = 0;
    opts.read_ahead = false;
    opts.cache_bytes = 32ull << 30;
    if (asterism_mem_available() < (44ull << 30))
        asterism_die("insufficient free RAM for fixed cache");
    asterism_engine *e = engine_open(&opts, err, sizeof(err));
    if (!e)
        asterism_die("%s", err);
    if (!e->mtp.present || e->gpu_head || e->gpu_experts)
        asterism_die("requires CPU with MTP");
    for (int t = 0; t < 4; t++) {
        int i = rep == 1 ? t : 3 - t;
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
        gen_opts g = {.max_tokens = LIMIT, .stop_ids = stops, .n_stop = 2, .spec = true};
        sampler_default(&g.sp);
        g.sp.temperature = 0;
        g.sp.seed = 123;
        count = 0;
        gen_result res;
        if (engine_generate(e, in, n, &g, emit, NULL, &res) || res.cached_tokens || !res.drafted)
            asterism_die("unexpected state");
        diag_counter *verify = g_diag.stage[PH_VERIFY];
        printf("%d,%d,%s,%d,%.8f,%.8f,%d,%d,%llu,%.8f,", rep, forecast_limit, cases[i].name, count, res.t_prefill,
               res.t_decode, res.drafted, res.accepted, (unsigned long long)verify[DG_PREFETCH].ssd_bytes,
               verify[DG_EXPERT_WAIT].cycles / g_diag.tsc_hz);
        for (int p = 0; p < count; p++)
            printf("%s%d", p ? " " : "", ids[p]);
        puts("");
        fflush(stdout);
        fprintf(stderr, "%d %d %s %.2f t/s\n", rep, forecast_limit, cases[i].name, count / res.t_decode);
    }
    engine_close(e);
}
