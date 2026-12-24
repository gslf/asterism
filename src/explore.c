// Validate token explorer requests and select a backend.
#include "explore/internal.h"

bool lab_valid(const jval *b) {
    const jval *prompt = json_get(b, "prompt"), *steps = json_get(b, "tokens");
    double offset = json_num(json_get(b, "offset"), json_get(b, "offset") ? -1 : 0);
    double seed = json_num(json_get(b, "seed"), json_get(b, "seed") ? -1 : 1);
    const jval *reasoning = json_get(b, "reasoning");
    return (!reasoning || reasoning->type == JBOOL) && offset >= 0 && offset <= 1000000 && offset == (int)offset &&
           seed >= 1 && seed <= 2147483648. && seed == (uint64_t)seed &&
           prompt && prompt->type == JSTR && prompt->len && prompt->len <= MAX_PROMPT &&
           strlen(prompt->str) == prompt->len && steps && steps->type == JARR && steps->len <= MAX_STEPS;
}

void explore_request(http_conn *c, const jval *b) {
    if (json_get(b, "reasoning") && json_get(b, "reasoning")->type != JBOOL) {
        http_send_json(c, 400, "{\"error\":\"Use a boolean for reasoning or omit it for a raw prefix.\"}");
        return;
    }
    if (!lab_valid(b)) { http_send_json(c, 400, "{\"error\":\"Enter a prompt of up to 8192 bytes and at most 256 tokens.\"}"); return; }
    if (!runtime_enter()) { http_send_json(c, 409, "{\"error\":\"Model is changing.\"}"); return; }
    settings st;
    settings_get(&st);
    if (!sampling_update(&st, b)) {
        runtime_leave();
        http_send_json(c, 400, "{\"error\":\"Invalid sampling parameters.\"}");
        return;
    }
    char error[512] = "";
    jw result;
    jw_init(&result);
    if (strcmp(json_str(json_get(b, "engine"), ""), run_engine()) ||
        strcmp(json_str(json_get(b, "model"), ""), run_model_id())) strcpy(error, "Model changed. Start a new exploration.");
    else if (json_get(b, "reasoning") && strcmp(run_engine(), INTERNAL_ENGINE))
        strcpy(error, "Reasoning controls require a model with a supported thinking template.");
    else if (!strcmp(run_engine(), INTERNAL_ENGINE)) {
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_kstr(&w, "prompt", json_str(json_get(b, "prompt"), ""));
        if (json_get(b, "reasoning")) jw_kbool(&w, "reasoning", json_bool(json_get(b, "reasoning"), false));
        jw_key(&w, "tokens"); jw_val(&w, json_get(b, "tokens"));
        jw_kbool(&w, "preview", json_bool(json_get(b, "preview"), false));
        jw_kint(&w, "offset", json_int(json_get(b, "offset"), 0));
        if (json_get(b, "seed")) jw_kint(&w, "seed", json_int(json_get(b, "seed"), 1));
        sampling_fields(&w, &st, NULL, NULL);
        jw_obj_end(&w);
        jval *v = lab_post("/v1/inspect", &w, error);
        if (v) jw_val(&result, v);
        json_free(v);
    } else if (!strcmp(run_engine(), "vllm")) lab_vllm_step(b, &st, &result, error);
    else if (!strcmp(run_engine(), "ollama")) lab_ollama_step(b, &st, &result, error);
    else strcpy(error, "Select a supported inference engine to explore tokens.");
    runtime_leave();
    if (*error) {
        jw_free(&result);
        jw_init(&result);
        jw_obj(&result); jw_kstr(&result, "error", error); jw_obj_end(&result);
    }
    http_send_json(c, *error ? 409 : 200, result.buf);
    jw_free(&result);
}
