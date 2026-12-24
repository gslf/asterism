// Model selection, downloads, benchmarking and sampling changes.
#include "internal.h"

static void a_engine(const char *v, const jval *f) {
    S.model_id[0] = 0;
    snprintf(S.inference_engine, sizeof(S.inference_engine), "%s", v);
    S.dirty |= R_VIEW | R_CARD;
}

static void a_model_choice(const char *v, const jval *f) {
    snprintf(S.model_id, sizeof(S.model_id), "%s", v);
    S.dirty |= R_VIEW | R_CARD;
}

static void a_model_download(const char *v, const jval *f) {
    if (!confirm("Download the selected model from Hugging Face? Check the size and available disk space first.")) return;
    jw w;
    jw_init(&w);
    jw_val(&w, f);
    net_req("POST", "/api/download", w.buf, on_settings, (intptr_t)"Download started.");
    jw_free(&w);
}

static void a_benchmark(const char *v, const jval *f) {
    net_req("POST", "/api/benchmark", "{}", on_settings, (intptr_t)"Benchmark started.");
}

static void a_model_save(const char *v, const jval *f) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "inference_engine", field(f, "inference_engine"));
    jw_kstr(&w, "model_id", field(f, "model_id"));
    post_settings(&w, "Preparing the selected model.");
}

static void a_sampling_save(const char *v, const jval *f) {
    static const char *keys[] = {"temperature", "min_p", "top_p", "top_k"};
    jw w;
    jw_init(&w);
    jw_obj(&w);
    for (int i = 0; i < 4; i++) {
        const char *value = field(f, keys[i]);
        char *end;
        double x = strtod(value, &end);
        if (!*value || *end) {
            jw_free(&w);
            toast_add("Enter a number in every field.", NULL, true);
            return;
        }
        jw_knum(&w, keys[i], x);
    }
    post_settings(&w, "Sampling settings saved.");
}

const action_entry model_actions[] = {
    {"engine", a_engine},
    {"model-choice", a_model_choice},
    {"model-download", a_model_download},
    {"model-save", a_model_save},
    {"benchmark", a_benchmark},
    {"sampling-save", a_sampling_save},
    {NULL, NULL}
};
