// Replay the same prompts using the ordinary engine objects. No instrumentation.
#include "common.h"

static bool emit_id(void *ctx, int token) {
    printf(" %d", token);
    return true;
}

int main(void) {
    asterism_engine *e = open_cpu();
    if (e->opt.spec_k || !q_cpu_screen(e)) asterism_die("expected automatic CPU decoding");
    char *line = NULL;
    size_t size = 0;
    while (getline(&line, &size, stdin) > 0) {
        char *name = strtok(line, "\t");
        strtok(NULL, "\t");
        char *limit = strtok(NULL, "\t"), *text = strtok(NULL, "\n");
        if (!text) asterism_die("bad test row");
        int32_t ids[1024];
        int n = prompt_ids(e, text, ids);
        if (n <= 0 || n >= 1024) asterism_die("prompt length");
        q_state_reset(e);
        e->ck_pos = e->cm_pos = -1;
        diag_reset();
        const int stops[] = {engine_eos(e), engine_eot(e)};
        gen_opts g = {.max_tokens=atoi(limit), .stop_ids=stops, .n_stop=2, .spec=true};
        sampler_default(&g.sp);
        g.sp.temperature = 0;
        g.sp.seed = 123;
        gen_result res;
        printf("%s,", name);
        if (engine_generate(e, ids, n, &g, emit_id, NULL, &res)) asterism_die("generation");
        printf(",%d,%d,%d,%d,%llu,%s\n", n, res.gen_tokens, res.drafted, res.accepted,
               (unsigned long long)g_diag.verify_steps, res.finish_reason);
        fflush(stdout);
    }
    free(line);
    engine_close(e);
}
