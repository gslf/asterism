// Keep a separate path per mode and reject stale token requests.
#include "internal.h"

static explorer_path paths[MODES];
explorer_path *lab = paths;
char *explorer_prefix;
int explorer_layer;
static int sequence;

bool explorer_supports_reasoning(void) {
    return !strcmp(json_str(json_get(S.st, "inference_engine"), ""), "asterism-inferenz");
}

int explorer_mode(void) { return (int)(lab - paths); }

const jval *explorer_frame(void) { return lab->frames[lab->depth]; }
const jval *explorer_options(void) { return json_get(explorer_frame(), "candidates"); }
static void request(int preview, int offset);
const char *explorer_piece(const jval *t) { return json_str(json_get(t, "text"), ""); }
bool explorer_stop(const jval *t) { return json_bool(json_get(t, "stop"), false); }
bool explorer_sampled(const jval *t) { return json_bool(json_get(t, "pick"), false); }

static void clear_branches(void) {
    for (int i = 0; i < lab->nbranches; i++) free(lab->branches[i]);
    free(lab->branches);
    lab->branches = NULL;
    lab->nbranches = 0;
}

static void rewind_to(int pos) {
    lab->playing = lab->pending = lab->ended = false;
    lab->refresh = lab->queued = false;
    sequence++;
    clear_branches();
    while (lab->depth > pos) {
        json_free(lab->frames[lab->depth]);
        lab->frames[lab->depth] = NULL;
        lab->chosen[--lab->depth] = NULL;
    }
    lab->live = lab->params[pos];
}

void explore_reset(void) {
    for (int i = 0; i < MODES; i++) {
        lab = &paths[i];
        rewind_to(0);
        json_free(lab->frames[0]);
    }
    memset(paths, 0, sizeof(paths));
    lab = paths;
    explorer_layer = 0;
    free(explorer_prefix);
    explorer_prefix = NULL;
    if (S.view == V_EXPLORE) S.dirty |= R_VIEW;
}

static void receive(int status, jval **body, intptr_t serial) {
    if (sequence != serial) return;
    lab->pending = false;
    bool refresh = lab->refresh;
    if (lab->queued) {
        lab->queued = false;
        request(-1, 0);
        return;
    }
    if (status != 200 || !*body) {
        lab->playing = false;
        if (refresh) lab->live = lab->params[lab->depth];
        else if (lab->preview < 0 && lab->depth) rewind_to(lab->depth - 1);
        refresh = false;
        toast_add(net_error(status, *body), NULL, true);
    } else if (lab->preview >= 0) {
        const char *text = json_str(json_get(*body, "preview"), "");
        if (!lab->branches) {
            lab->nbranches = (int)explorer_options()->len;
            lab->branches = calloc(lab->nbranches, sizeof(char *));
        }
        free(lab->branches[lab->preview]);
        lab->branches[lab->preview] = strdup(*text ? text : " [end]");
    } else {
        clear_branches();
        json_free(lab->frames[lab->depth]);
        lab->frames[lab->depth] = *body;
        lab->live = lab->params[lab->depth] = lab->sent;
        *body = NULL;
        if (!explorer_options() || !explorer_options()->child) lab->ended = true;
        if (lab->ended || lab->depth == LIMIT || S.view != V_EXPLORE) lab->playing = false;
        if (lab->playing) js_timer(T_EXPLORE, 450);
    }
    if (S.view == V_EXPLORE) S.dirty |= refresh && !lab->ended ? R_EXPLORE : R_VIEW;
}

static void request(int preview, int offset) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "prompt", explorer_prefix);
    if (explorer_mode() != RAW) jw_kbool(&w, "reasoning", explorer_mode() == THINK);
    jw_kstr(&w, "engine", json_str(json_get(S.st, "inference_engine"), ""));
    jw_kstr(&w, "model", json_str(json_get(S.st, "model_id"), ""));
    jw_kbool(&w, "preview", preview >= 0);
    lab->sent = lab->live;
    lab->refresh = preview < 0 && explorer_frame();
    jw_knum(&w, "temperature", lab->live.temperature);
    jw_knum(&w, "min_p", lab->live.min_p);
    jw_kint(&w, "offset", offset);
    if (json_get(explorer_frame(), "seed")) jw_kint(&w, "seed", json_int(json_get(explorer_frame(), "seed"), 1));
    jw_key(&w, "tokens");
    jw_arr(&w);
    for (int i = 0; i < lab->depth + (preview >= 0); i++) {
        const jval *t = i < lab->depth ? lab->chosen[i] : json_at(explorer_options(), preview);
        int id = (int)json_int(json_get(t, "id"), -1);
        if (id >= 0) jw_int(&w, id);
        else jw_str(&w, explorer_piece(t));
    }
    jw_arr_end(&w);
    jw_obj_end(&w);
    lab->pending = true;
    lab->preview = preview;
    net_req("POST", "/api/explore", w.buf, receive, ++sequence);
    jw_free(&w);
}

static void choose(const jval *token) {
    if (!token || lab->pending || lab->ended || lab->depth >= LIMIT) return;
    clear_branches();
    lab->chosen[lab->depth++] = token;
    if (explorer_stop(token) || lab->depth == LIMIT) {
        lab->playing = false;
        lab->ended = true;
    } else request(-1, 0);
}

const jval *explorer_next_token(void) {
    if (json_get(explorer_frame(), "draw")) return json_get(explorer_frame(), "draw");
    for (const jval *t = explorer_options() ? explorer_options()->child : NULL; t; t = t->next)
        if (explorer_sampled(t)) return t;
    return NULL;
}

void explore_tick(void) {
    if (S.view != V_EXPLORE) lab->playing = false;
    if (lab->playing && !lab->pending) {
        choose(explorer_next_token());
        S.dirty |= R_VIEW;
    }
}

static tuning defaults(void) {
    return (tuning){json_num(json_path(S.st, "settings.temperature"), .5),
                    json_num(json_path(S.st, "settings.min_p"), 0)};
}

void explore_action(const char *v, const jval *f) {
    if (S.view != V_EXPLORE) return;
    if (!strcmp(v, "tune") && explorer_options() && !lab->ended) {
        const char *temp = json_str(json_get(f, "temperature"), "");
        const char *minp = json_str(json_get(f, "min_p"), "");
        char *end1, *end2;
        tuning desired = {strtod(temp, &end1), strtod(minp, &end2)};
        if (!*temp || !*minp || *end1 || *end2 || !(desired.temperature >= 0 && desired.temperature <= 2 &&
            desired.min_p >= 0 && desired.min_p <= 1)) return;
        lab->live = desired;
        lab->playing = false;
        if (lab->pending) lab->queued = true;
        else request(-1, 0);
        S.dirty |= R_EXPLORE;
        return;
    }
    S.dirty |= R_VIEW;
    if (!strcmp(v, "pause")) { lab->playing = false; return; }
    if (!strcmp(v, "reset")) { explore_reset(); return; }
    if (lab->pending) return;
    if (!strcmp(v, "start")) {
        const char *prompt = json_str(json_get(f, "prompt"), "");
        explore_reset();
        int start = atoi(json_str(json_get(f, "mode"), "0"));
        if (explorer_supports_reasoning() && start >= 0 && start < MODES) lab = &paths[start];
        explorer_prefix = strdup(prompt);
        lab->live = defaults();
        if (!*prompt || strlen(prompt) > 8192) {
            toast_add("Enter a text prefix of up to 8192 bytes.", NULL, true);
            return;
        }
        request(-1, 0);
    } else if (!strncmp(v, "mode-", 5) && explorer_prefix && explorer_supports_reasoning()) {
        int next = atoi(v + 5);
        if (next < 0 || next >= MODES || next == explorer_mode()) return;
        lab->playing = false;
        tuning current = lab->live;
        lab = &paths[next];
        if (!lab->frames[0]) {
            lab->live = current;
            request(-1, 0);
        }
    } else if (!strcmp(v, "end-reasoning")) {
        lab->playing = false;
        choose(json_get(explorer_frame(), "end_reasoning"));
    } else if (!strncmp(v, "layer-", 6)) {
        const jval *rows = json_get(explorer_frame(), "routing");
        int l = atoi(v + 6);
        if (rows && l >= 0 && l < (int)rows->len) explorer_layer = l;
    } else if (!strcmp(v, "defaults") && explorer_options()) {
        lab->playing = false;
        lab->live = defaults();
        request(-1, 0);
    } else if (!strncmp(v, "page-", 5) && explorer_options()) {
        int pos = atoi(v + 5);
        if (!strcmp(v, "page-go")) pos = atoi(json_str(json_get(f, "rank"), "")) - 1;
        if (pos >= 0 && pos < json_int(json_get(explorer_frame(), "total"), 0)) {
            lab->playing = false;
            request(-1, pos);
        }
    } else if (!strncmp(v, "back-", 5)) {
        int n = atoi(v + 5);
        if (n >= 0 && n < lab->depth) rewind_to(n);
    } else if (!strcmp(v, "next") || !strcmp(v, "play")) {
        lab->playing = !strcmp(v, "play");
        choose(explorer_next_token());
    } else if (!strncmp(v, "pick-", 5) || !strncmp(v, "peek-", 5)) {
        int n = atoi(v + 5);
        const jval *t = n >= 0 && explorer_options() && n < (int)explorer_options()->len ? json_at(explorer_options(), n) : NULL;
        lab->playing = false;
        if (t && v[1] == 'i') choose(t);
        else if (t && !explorer_stop(t)) request(n, 0);
    }
}
