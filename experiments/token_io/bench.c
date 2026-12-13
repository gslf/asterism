#include "lab.h"
#include "diag.h"
#include "chat.h"
#include "util.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { LIMIT = 48 };
enum variant mode;
counters metrics;
static float reference[LIMIT][Q_VOCAB];
static int recording, ref_n, generated, ids[LIMIT];
static const char *names[] = {"base", "A", "B", "C"};
static const char *speed_prompts[] = {
    "Spiega in italiano come funziona un database relazionale e fai tre esempi di query SQL.",
    "Scrivi solo codice Python. Definisci le funzioni quadrato, cubo, quarta, quinta e sesta, una per ogni potenza di "
    "x. Usa def e return.",
    "Genera un array JSON di 9 oggetti, uno per riga, con id progressivo da 1 a 9 e campo attivo sempre true. Solo "
    "JSON.",
    "Ricopia esattamente il testo seguente senza aggiungere altro.\n\nLa mattina il custode apre il cancello del "
    "giardino, controlla il livello della fontana e raccoglie le foglie cadute. Prima di mezzogiorno arriva una "
    "famiglia in bicicletta e si ferma a riposare sotto la grande quercia accanto al sentiero di ghiaia."};
static const char *speed_tasks[] = {"prosa", "python", "json", "copia"};
static const char *quality_prompts[] = {
    "Calcola (84 - 17) * 6 + 25. Rispondi solo con il numero intero.",
    "Ordina in ordine crescente questi numeri: 31, -8, 2, 0, 17, -3, 2. Rispondi solo con un array JSON.",
    "Il pacco AZ-71 contiene 12 quaderni e va a Torino. Rispondi con il solo oggetto JSON con chiavi codice, "
    "quantita (intero) e citta. Non usare Markdown.",
    "Riporta esclusivamente e alla lettera la frase seguente, senza virgolette o spiegazioni.\n\n"
    "Alle 07:45, il treno regionale per Parma parte dal binario 6. Il viaggio dura 52 minuti."
};
static const char *quality_tasks[] = {"calcolo", "ordine", "estrazione", "trascrizione"};
static const char **tasks, **prompts;
static bool quality;

void check_scores(int pos, const float *scores) {
    if (pos >= LIMIT)
        return;
    if (recording) {
        memcpy(reference[pos], scores, sizeof(reference[pos]));
        ref_n = pos + 1;
    } else if (pos < ref_n) {
        metrics.checked++;
        if (memcmp(reference[pos], scores, sizeof(reference[pos]))) {
            metrics.changed++;
            for (int i = 0; i < Q_VOCAB; i++) {
                double d = fabs((double)scores[i] - reference[pos][i]);
                if (!isfinite(d))
                    asterism_die("invalid logits");
                if (d > metrics.max_delta)
                    metrics.max_delta = d;
            }
        }
    }
}

static bool emit(void *ud, int id) {
    if (generated >= LIMIT)
        asterism_die("too many tokens");
    ids[generated++] = id;
    return true;
}

static void trial(asterism_engine *e, int task, int round, enum variant v) {
    mode = v;
    recording = round == 0 && v == BASE;
    metrics = (counters){0};
    generated = 0;
    q_state_reset(e);
    e->ck_pos = e->cm_pos = -1;
    memset(e->pred_valid, 0, sizeof(e->pred_valid));
    diag_reset();
    cache_reset();
    jw msg;
    jw_init(&msg);
    jw_arr(&msg);
    jw_obj(&msg);
    jw_kstr(&msg, "role", "user");
    jw_kstr(&msg, "content", prompts[task]);
    jw_obj_end(&msg);
    jw_arr_end(&msg);
    char err[512];
    jval *messages = json_parse(msg.buf, msg.len, err, sizeof(err));
    char *text = chat_render(messages, NULL, "none", true);
    int32_t input[1024];
    int n = tok_encode(e->tok, text, strlen(text), true, input, 1024);
    if (n <= 0 || n >= 1024)
        asterism_die("prompt length");
    free(text);
    json_free(messages);
    jw_free(&msg);
    int32_t stops[] = {engine_eos(e), engine_eot(e)};
    gen_opts opt = {.max_tokens = LIMIT, .spec = true, .stop_ids = stops, .n_stop = 2};
    sampler_default(&opt.sp);
    opt.sp.temperature = 0;
    opt.sp.seed = 123;
    opt.sp.top_k = 20;
    opt.sp.top_p = 0.95f;
    gen_result res;
    if (engine_generate(e, input, n, &opt, emit, NULL, &res) || res.cached_tokens || !generated ||
        generated != res.gen_tokens || (!recording && metrics.checked < generated && generated <= ref_n))
        asterism_die("unexpected benchmark state");
    if (mode == PACKED && !res.drafted)
        asterism_die("no verification steps");
    if (mode == CACHE && !metrics.probes)
        asterism_die("cache inactive");
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "task", tasks[task]);
    jw_kint(&w, "round", round);
    jw_kstr(&w, "variant", names[v]);
    jw_kint(&w, "prompt", n);
    jw_kint(&w, "tokens", generated);
    jw_knum(&w, "ttft", res.ttft);
    jw_knum(&w, "seconds", res.t_decode);
    jw_knum(&w, "tps", generated / res.t_decode);
    jw_kstr(&w, "finish", res.finish_reason);
    jw_kint(&w, "steps", g_diag.verify_steps);
    jw_kint(&w, "drafted", res.drafted);
    jw_kint(&w, "accepted", res.accepted);
    jw_kint(&w, "copy", metrics.proposed[COPY]);
    jw_kint(&w, "copy_ok", metrics.accepted[COPY]);
    jw_kint(&w, "template", metrics.proposed[TEMPLATE]);
    jw_kint(&w, "template_ok", metrics.accepted[TEMPLATE]);
    jw_kint(&w, "max_k", metrics.longest);
    jw_kint(&w, "hits", metrics.hits);
    jw_kint(&w, "probes", metrics.probes);
    jw_kint(&w, "full_hits", metrics.full_hits);
    jw_knum(&w, "initial_ms", metrics.initial_ms);
    jw_knum(&w, "attention_ms", g_diag.stage[PH_VERIFY][DG_ATTN_CORE].cycles * 1000. / g_diag.tsc_hz);
    jw_knum(&w, "wait_ms", g_diag.stage[PH_VERIFY][DG_EXPERT_WAIT].cycles * 1000. / g_diag.tsc_hz);
    jw_kint(&w, "checked", metrics.checked);
    jw_kint(&w, "changed", metrics.changed);
    jw_knum(&w, "max_delta", metrics.max_delta);
    if (quality) {
        char response[65536];
        size_t used = 0;
        for (int i = 0; i < generated; i++) {
            size_t len;
            const char *piece = tok_piece(e->tok, ids[i], &len);
            if (!piece || len > sizeof(response) - used)
                asterism_die("invalid response");
            memcpy(response + used, piece, len);
            used += len;
        }
        jw_key(&w, "text");
        jw_strn(&w, response, used);
    }
    jw_key(&w, "ids");
    jw_arr(&w);
    for (int i = 0; i < generated; i++)
        jw_int(&w, ids[i]);
    jw_arr_end(&w);
    jw_obj_end(&w);
    puts(w.buf);
    fflush(stdout);
    jw_free(&w);
    fprintf(stderr, "%s r%d %s %.2f t/s, logits %d/%d different\n", tasks[task], round, names[v],
            generated / res.t_decode, metrics.changed, metrics.checked);
}

int main(int argc, char **argv) {
    quality = argc == 4 && !strcmp(argv[3], "--quality");
    if (argc != 3 && !quality)
        asterism_die("usage: compare model.gguf temporary-scores-file [--quality]");
    tasks = quality ? quality_tasks : speed_tasks;
    prompts = quality ? quality_prompts : speed_prompts;
    setenv("ASTERISM_CUDA", "0", 1);
    unsetenv("ASTERISM_IMATRIX");
    asterism_opts opts;
    asterism_opts_default(&opts);
    opts.model_path = argv[1];
    opts.hotlist = argv[2];
    opts.ctx = 2048;
    opts.state_dir = "off";
    opts.prefix_cache = 0;
    opts.read_ahead = false;
    opts.ram_reserve_gb = 22;
    char err[512];
    asterism_engine *e = engine_open(&opts, err, sizeof(err));
    if (!e)
        asterism_die("%s", err);
    if (!e->mtp.present || e->gpu_head || e->gpu_experts)
        asterism_die("CPU Q4Q8 with MTP required");
    pack_weights(e);
    for (int task = 0; task < 4; task++) {
        trial(e, task, 0, BASE);
        if (quality) {
            for (int v = ADAPTIVE; v <= CACHE; v++)
                trial(e, task, 1, v);
            continue;
        }
        trial(e, task, 0, ADAPTIVE);
        for (int r = 1; r <= 2; r++)
            for (int i = 0; i < 4; i++)
                trial(e, task, r, (task + (r == 1 ? i : 3 - i)) % 4);
    }
    free_weights(e);
    engine_close(e);
}
