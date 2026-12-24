// Sampling values, Telegram pairing and persisted runtime preferences.
#define _GNU_SOURCE
#include "internal.h"
#include <math.h>

bool sampling_update(settings *s, const jval *v) {
    double temp = json_num(json_get(v, "temperature"), json_get(v, "temperature") ? -1 : s->temperature);
    double minp = json_num(json_get(v, "min_p"), json_get(v, "min_p") ? -1 : s->min_p);
    double topp = json_num(json_get(v, "top_p"), json_get(v, "top_p") ? -1 : s->top_p);
    double topk = json_num(json_get(v, "top_k"), json_get(v, "top_k") ? -1 : s->top_k);
    if (!(temp >= 0 && temp <= 2 && minp >= 0 && minp <= 1 && topp > 0 && topp <= 1 &&
          topk >= 0 && topk <= 1024 && topk == (int)topk)) return false;
    s->temperature = temp;
    s->min_p = minp;
    s->top_p = topp;
    s->top_k = (int)topk;
    return true;
}

// The generic OpenAI endpoint accepts only the standard fields. The
// managed Ollama model also carries min_p and top_k in its Modelfile.
void sampling_fields(jw *w, const settings *s, const jval *overrides, const char *engine) {
    if (!json_get(overrides, "temperature")) jw_knum(w, "temperature", s->temperature);
    if (!json_get(overrides, "top_p")) jw_knum(w, "top_p", s->top_p);
    if (engine && (!strcmp(engine, "external") || !strcmp(engine, "ollama"))) return;
    if (!json_get(overrides, "min_p")) jw_knum(w, "min_p", s->min_p);
    if (!json_get(overrides, "top_k")) jw_kint(w, "top_k", !s->top_k && engine && !strcmp(engine, "vllm") ? -1 : s->top_k);
}

void settings_get(settings *s) { settings_read(store_root(), s); }

void settings_read(const char *dir, settings *s) {
    char path[4096];
    char *def = dir ? NULL : os_data_dir();
    snprintf(path, sizeof(path), "%s/settings.json", dir ? dir : def);
    free(def);
    pthread_mutex_lock(&store_mutex);
    jval *v = store_read_json(path);
    pthread_mutex_unlock(&store_mutex);
    memset(s, 0, sizeof(*s));
    store_copy(s->mode, sizeof(s->mode), v, "mode", "auto");
    store_copy(s->effort, sizeof(s->effort), v, "effort", "medium");
    store_copy(s->inference_engine, sizeof(s->inference_engine), v, "inference_engine", "");
    store_copy(s->model_id, sizeof(s->model_id), v, "model_id", "");
    store_copy(s->tg_token, sizeof(s->tg_token), v, "telegram_token", "");
    store_copy(s->tg_api, sizeof(s->tg_api), v, "telegram_api", "https://api.telegram.org");
    store_copy(s->tg_session, sizeof(s->tg_session), v, "telegram_session", "");
    s->tg_owner = (long long)json_num(json_get(v, "telegram_owner"), 0);
    s->temperature = 0.5;
    s->top_p = 0.95;
    s->top_k = 20;
    sampling_update(s, v);
    s->context = (int)json_num(json_get(v, "context"), 32768);
    s->sandbox_net = json_bool(json_get(v, "sandbox_net"), false);
    store_copy(s->search_url, sizeof(s->search_url), v, "search_url", "");
    store_copy(s->whisper, sizeof(s->whisper), v, "whisper", "");
    store_copy(s->whisper_model, sizeof(s->whisper_model), v, "whisper_model", "");
    store_copy(s->remote_key, sizeof(s->remote_key), v, "remote_key", "");
    if (!mode_valid(s->mode)) snprintf(s->mode, sizeof(s->mode), "auto");
    if (!effort_valid(s->effort)) snprintf(s->effort, sizeof(s->effort), "medium");
    json_free(v);
}

// Merge just the selection on activation. Concurrent settings edits (including
// Telegram pairing) must neither be lost nor overwrite a successful switch.
static bool write_settings(const settings *s, const char *engine, const char *model) {
    char path[4096];
    store_path_of(path, sizeof(path), "settings.json", NULL, NULL);
    pthread_mutex_lock(&store_mutex);
    jval *old = store_read_json(path);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "inference_engine", engine ? engine : json_str(json_get(old, "inference_engine"), ""));
    jw_kstr(&w, "model_id", model ? model : json_str(json_get(old, "model_id"), ""));
    if (!s) {
        for (const jval *k = old ? old->child : NULL; k; k = k->next) {
            if (!strcmp(k->key, "inference_engine") || !strcmp(k->key, "model_id")) continue;
            jw_key(&w, k->key);
            jw_val(&w, k);
        }
    } else {
        jw_kstr(&w, "mode", s->mode);
        jw_kstr(&w, "effort", s->effort);
        jw_kstr(&w, "telegram_token", s->tg_token);
        jw_kint(&w, "telegram_owner", s->tg_owner);
        jw_kstr(&w, "telegram_api", s->tg_api);
        jw_kstr(&w, "telegram_session", s->tg_session);
        sampling_fields(&w, s, NULL, NULL);
        jw_kint(&w, "context", s->context);
        jw_kbool(&w, "sandbox_net", s->sandbox_net);
        jw_kstr(&w, "search_url", s->search_url);
        jw_kstr(&w, "whisper", s->whisper);
        jw_kstr(&w, "whisper_model", s->whisper_model);
        jw_kstr(&w, "remote_key", s->remote_key);
    }
    json_free(old);
    jw_obj_end(&w);
    bool ok = os_write_file(path, w.buf, w.len);
    pthread_mutex_unlock(&store_mutex);
    jw_free(&w);
    return ok;
}

bool settings_put(const settings *s) { return write_settings(s, NULL, NULL); }
bool settings_select(const char *engine, const char *model) { return write_settings(NULL, engine, model); }
