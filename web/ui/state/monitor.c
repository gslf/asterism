// Sample diagnostics and update the performance history.
#include "internal.h"

static void sample(float *series, double value) {
    if (S.nh == HIST_N) memmove(series, series + 1, sizeof(float) * (HIST_N - 1));
    series[S.nh == HIST_N ? HIST_N - 1 : S.nh] = (float)value;
}

static void sample_gpus(void) {
    const jval *arr = json_get(S.diag, "host_gpus");
    const jval *g = arr ? arr->child : NULL;
    for (int i = 0; i < GPU_HISTORY_N; i++) {
        gpu_history *h = &S.gpus[i];
        if (!g) {
            h->id[0] = 0;
            continue;
        }
        const char *id = json_str(json_get(g, "id"), "");
        bool reset = !S.nh || strcmp(h->id, id);
        if (reset) snprintf(h->id, sizeof(h->id), "%s", id);
        // Keep gaps distinct from zero and never join lines across device changes.
        float *series[] = {h->load, h->used, h->temp, h->power, h->awake, h->clock};
        const char *keys[] = {"utilization_fraction", "vram_used_bytes", "temperature_celsius",
                              "power_watts", "awake_fraction", "clock_mhz"};
        for (size_t j = 0; j < sizeof(series) / sizeof(*series); j++) {
            if (reset && S.nh) series[j][S.nh - 1] = -1;
            sample(series[j], json_num(json_get(g, keys[j]), -1));
        }
        g = g->next;
    }
}

static void on_diag(int status, jval **body, intptr_t arg) {
    if (arg != S.diag_epoch) return;
    S.polling_diag = false;
    S.diag_down = status != 200 || !*body || (*body)->type != JOBJ;
    if (S.diag_down) {
        json_free(S.diag);
        S.diag = NULL;
        S.nh = 0;
        S.dirty |= R_CARD | (S.view == V_MONITOR ? R_VIEW | R_HEAD : 0);
        return;
    }
    json_free(S.diag);
    S.diag = *body;
    *body = NULL;
    if (S.view == V_MONITOR || !json_get(S.diag, "diag")) {
        const jval *d = json_get(S.diag, "diag"), *c = json_get(S.diag, "cache");
        if (d) {
            double read = json_num(json_get(c, "bytes_read"), 0);
            sample(S.h_tps, json_num(json_get(d, "decode_tps_8"), 0));
            sample(S.h_hit, json_num(json_get(c, "hit_rate_recent"), 0));
            sample(S.h_ssd, S.nh && read >= S.last_ssd ? (read - S.last_ssd) / 1e6 : 0);
            S.last_ssd = read;
        } else {
            double now = now_s(), dt = now - S.last_sample;
            double generated = json_num(json_get(S.diag, "generation_tokens_total"), -1);
            if (dt > 3 || dt < 0 || generated < S.last_generated) S.nh = 0;
            S.live_tps = S.nh && dt > 0 && S.last_generated >= 0 ? (generated - S.last_generated) / dt : 0;
            S.last_sample = now;
            S.last_generated = generated;
            double running = json_num(json_get(S.diag, "running"), 0);
            sample(S.h_tps, S.live_tps);
            sample(S.h_cpu, json_num(json_get(S.diag, "host_cpu_fraction"), 0));
            sample(S.h_ram, json_num(json_get(S.diag, "host_ram_fraction"), 0));
            sample(S.h_running, running);
            sample(S.h_waiting, json_num(json_get(S.diag, "waiting"), 0));
            sample(S.h_kv, json_num(json_get(S.diag, "kv_fraction"), 0));
        }
        sample_gpus();
        if (S.nh < HIST_N) S.nh++;
        if (S.view == V_MONITOR) S.dirty |= R_VIEW | R_HEAD;
    }
    S.dirty |= R_CARD;
}

void ui_poll_diag(void) {
    if (S.offline || S.polling_diag || !has_monitor()) return;
    S.polling_diag = true;
    net_req("GET", "/v1/diag", NULL, on_diag, S.diag_epoch);
}
