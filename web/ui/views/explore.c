// Each retained frame owns the alternatives for one position. Rewind discards
// only its descendants, so the exact choice that was overridden stays visible.
#include "views.h"
#include "../js.h"
#include "../net.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { LIMIT = 256 };
typedef struct {
    double temperature, min_p;
} tuning;
enum { RAW, DIRECT, THINK, MODES };
static const char *const modes[] = {"Raw prefix", "Reasoning off", "Reasoning on"};
static char *prefix;
static int sequence, selected_layer;

// Each mode keeps its own branch. Only the original prompt is shared.
static struct {
    jval *frames[LIMIT + 1];
    const jval *chosen[LIMIT];
    int depth, preview;
    bool pending, playing, ended;
    tuning params[LIMIT + 1], live, sent;
    bool refresh, queued;
    char **branches;
    int nbranches;
} paths[MODES], *lab = paths;

static bool supports_reasoning(void) {
    return !strcmp(json_str(json_get(S.st, "inference_engine"), ""), "asterism-inferenz");
}

static int mode(void) { return (int)(lab - paths); }

static const jval *frame(void) { return lab->frames[lab->depth]; }
static const jval *options(void) { return json_get(frame(), "candidates"); }
static void request(int preview, int offset);
static const char *piece(const jval *t) { return json_str(json_get(t, "text"), ""); }
static bool stop(const jval *t) { return json_bool(json_get(t, "stop"), false); }
static bool sampled(const jval *t) { return json_bool(json_get(t, "pick"), false); }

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
    selected_layer = 0;
    free(prefix);
    prefix = NULL;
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
            lab->nbranches = (int)options()->len;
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
        if (!options() || !options()->child) lab->ended = true;
        if (lab->ended || lab->depth == LIMIT || S.view != V_EXPLORE) lab->playing = false;
        if (lab->playing) js_timer(T_EXPLORE, 450);
    }
    if (S.view == V_EXPLORE) S.dirty |= refresh && !lab->ended ? R_EXPLORE : R_VIEW;
}

static void request(int preview, int offset) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "prompt", prefix);
    if (mode() != RAW) jw_kbool(&w, "reasoning", mode() == THINK);
    jw_kstr(&w, "engine", json_str(json_get(S.st, "inference_engine"), ""));
    jw_kstr(&w, "model", json_str(json_get(S.st, "model_id"), ""));
    jw_kbool(&w, "preview", preview >= 0);
    lab->sent = lab->live;
    lab->refresh = preview < 0 && frame();
    jw_knum(&w, "temperature", lab->live.temperature);
    jw_knum(&w, "min_p", lab->live.min_p);
    jw_kint(&w, "offset", offset);
    if (json_get(frame(), "seed")) jw_kint(&w, "seed", json_int(json_get(frame(), "seed"), 1));
    jw_key(&w, "tokens");
    jw_arr(&w);
    for (int i = 0; i < lab->depth + (preview >= 0); i++) {
        const jval *t = i < lab->depth ? lab->chosen[i] : json_at(options(), preview);
        int id = (int)json_int(json_get(t, "id"), -1);
        if (id >= 0) jw_int(&w, id);
        else jw_str(&w, piece(t));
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
    if (stop(token) || lab->depth == LIMIT) {
        lab->playing = false;
        lab->ended = true;
    } else request(-1, 0);
}

static const jval *next_token(void) {
    if (json_get(frame(), "draw")) return json_get(frame(), "draw");
    for (const jval *t = options() ? options()->child : NULL; t; t = t->next)
        if (sampled(t)) return t;
    return NULL;
}

void explore_tick(void) {
    if (S.view != V_EXPLORE) lab->playing = false;
    if (lab->playing && !lab->pending) {
        choose(next_token());
        S.dirty |= R_VIEW;
    }
}

static tuning defaults(void) {
    return (tuning){json_num(json_path(S.st, "settings.temperature"), .5),
                    json_num(json_path(S.st, "settings.min_p"), 0)};
}

void explore_action(const char *v, const jval *f) {
    if (S.view != V_EXPLORE) return;
    if (!strcmp(v, "tune") && options() && !lab->ended) {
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
        if (supports_reasoning() && start >= 0 && start < MODES) lab = &paths[start];
        prefix = strdup(prompt);
        lab->live = defaults();
        if (!*prompt || strlen(prompt) > 8192) {
            toast_add("Enter a text prefix of up to 8192 bytes.", NULL, true);
            return;
        }
        request(-1, 0);
    } else if (!strncmp(v, "mode-", 5) && prefix && supports_reasoning()) {
        int next = atoi(v + 5);
        if (next < 0 || next >= MODES || next == mode()) return;
        lab->playing = false;
        tuning current = lab->live;
        lab = &paths[next];
        if (!lab->frames[0]) {
            lab->live = current;
            request(-1, 0);
        }
    } else if (!strcmp(v, "end-reasoning")) {
        lab->playing = false;
        choose(json_get(frame(), "end_reasoning"));
    } else if (!strncmp(v, "layer-", 6)) {
        const jval *rows = json_get(frame(), "routing");
        int l = atoi(v + 6);
        if (rows && l >= 0 && l < (int)rows->len) selected_layer = l;
    } else if (!strcmp(v, "defaults") && options()) {
        lab->playing = false;
        lab->live = defaults();
        request(-1, 0);
    } else if (!strncmp(v, "page-", 5) && options()) {
        int pos = atoi(v + 5);
        if (!strcmp(v, "page-go")) pos = atoi(json_str(json_get(f, "rank"), "")) - 1;
        if (pos >= 0 && pos < json_int(json_get(frame(), "total"), 0)) {
            lab->playing = false;
            request(-1, pos);
        }
    } else if (!strncmp(v, "back-", 5)) {
        int n = atoi(v + 5);
        if (n >= 0 && n < lab->depth) rewind_to(n);
    } else if (!strcmp(v, "next") || !strcmp(v, "play")) {
        lab->playing = !strcmp(v, "play");
        choose(next_token());
    } else if (!strncmp(v, "pick-", 5) || !strncmp(v, "peek-", 5)) {
        int n = atoi(v + 5);
        const jval *t = n >= 0 && options() && n < (int)options()->len ? json_at(options(), n) : NULL;
        lab->playing = false;
        if (t && v[1] == 'i') choose(t);
        else if (t && !stop(t)) request(n, 0);
    }
}

static void label(buf *b, const jval *t) {
    const char *p = piece(t);
    if (!*p) { buf_s(b, "·byte·"); return; }
    for (const char *q = p; *q; q++) {
        if (*q == ' ') buf_s(b, "␣");
        else if (*q == '\n') buf_s(b, "↵");
        else if (*q == '\t') buf_s(b, "⇥");
        else if (*q == '\r') buf_s(b, "␍");
        else buf_escn(b, q, 1);
    }
}

static void percentage(buf *b, double value) {
    if (value > 0 && value < .0001) buf_f(b, "%.3g%%", value * 100);
    else buf_f(b, "%.2f%%", value * 100);
}

static void knob(buf *b, const char *key, const char *name, double value, int max) {
    buf_f(b, "<div class=\"lab-knob\" data-live data-a=\"explore\" data-v=\"tune\">"
        "<label for=\"lab-%s\">%s</label>"
        "<input id=\"lab-%s\" type=\"number\" min=\"0\" max=\"%d\" step=\"any\" name=\"%s\" value=\"%.6g\">"
        "<input type=\"range\" aria-label=\"%s slider\" min=\"0\" max=\"%d\" step=\"0.001\" value=\"%.6g\"></div>",
        key, name, key, max, key, value, name, max, value);
}

static void controls(buf *b) {
    buf_s(b, "<div class=\"lab-tuning\" data-form=\"lab-tuning\">");
    knob(b, "temperature", "Temperature", lab->live.temperature, 2);
    knob(b, "min_p", "Min P", lab->live.min_p, 1);
    buf_s(b, "<button class=\"btn\" data-a=\"explore\" data-v=\"defaults\">Use settings</button></div>");
}

static void pager(buf *b, int offset, int shown, int total) {
    if (!offset && shown == total) return;
    const char *prev = !offset || lab->pending ? " disabled" : "";
    const char *next = offset + shown >= total || lab->pending ? " disabled" : "";
    int size = (int)json_int(json_get(frame(), "page_size"), shown);
    buf_f(b, "<div class=\"lab-pages\" data-form=\"jump\">"
          "<span>%d–%d of %d</span>"
          "<button class=\"btn\" data-a=\"explore\" data-v=\"page-0\"%s>First</button>"
          "<button class=\"btn\" data-a=\"explore\" data-v=\"page-%d\"%s>Previous</button>"
          "<button class=\"btn\" data-a=\"explore\" data-v=\"page-%d\"%s>Next page</button>"
          "<button class=\"btn\" data-a=\"explore\" data-v=\"page-%d\"%s>Last</button>"
          "<input name=\"rank\" type=\"number\" min=\"1\" max=\"%d\" aria-label=\"Token rank\" placeholder=\"Rank\">"
          "<button class=\"btn\" data-a=\"explore\" data-v=\"page-go\" data-submit%s>Go</button></div>",
          offset+1, offset+shown, total, prev, offset < size ? 0 : offset-size, prev, offset+shown, next,
          ((total-1)/size)*size, next, total, lab->pending ? " disabled" : "");
}

static void alternatives(buf *b) {
    bool filtered = json_get(options()->child, "filtered") != NULL;
    int offset = (int)json_int(json_get(frame(), "offset"), 0);
    int shown = (int)options()->len;
    int total = (int)json_int(json_get(frame(), "total"), shown);
    bool partial = json_bool(json_get(frame(), "partial"), false);
    buf_f(b, "<section class=\"distribution\"><div class=\"lab-head\"><h3>Next token · %d</h3>"
          "<strong aria-live=\"polite\">%d%s match Min P</strong></div>", lab->depth + 1, total, partial ? "+" : "");
    if (partial) buf_s(b, "<p class=\"lab-limit\">Ollama returns up to 20 alternatives. More may pass Min P.</p>");
    if (filtered) {
        buf_f(b, "<p class=\"mu\">Top K %d and Top P %.3g leave %d for the draw. You can choose any listed token.</p>",
              (int)json_int(json_path(S.st, "settings.top_k"), 20), json_num(json_path(S.st, "settings.top_p"), .95),
              (int)json_int(json_get(frame(), "draw_count"), shown));
    }
    if (json_get(frame(), "draw")) {
        int rank = (int)json_int(json_get(frame(), "draw_rank"), 0);
        buf_f(b, "<button class=\"btn\" data-a=\"explore\" data-v=\"page-%d\"%s>Show draw · #%d ",
              rank, lab->pending ? " disabled" : "", rank+1);
        label(b, json_get(frame(), "draw"));
        buf_s(b, "</button>");
    }
    pager(b, offset, shown, total);
    buf_s(b, "<div class=\"token-row captions\"><span>Token</span><span>Model</span>"
             "<span title=\"After temperature and Min P\">Adjusted</span>");
    buf_s(b, filtered ? "<span>Final</span>" : "<span></span>");
    buf_s(b, "<span></span></div>");
    int i = 0;
    for (const jval *t = options()->child; t; t = t->next, i++) {
        double p = json_num(json_get(t, "prob"), 0);
        const char *disabled = lab->pending ? " disabled" : "";
        buf_f(b, "<div class=\"token-row%s\"><button class=\"alternative\" data-a=\"explore\" data-v=\"pick-%d\"%s>"
                 "<span class=\"piece\">", sampled(t) ? " drawn" : "", i, disabled);
        buf_f(b, "<small>%d</small><code>", offset+i+1);
        label(b, t);
        buf_s(b, "</code>");
        int id = (int)json_int(json_get(t, "id"), -1);
        if (id >= 0) buf_f(b, "<small>#%d</small>", id);
        if (sampled(t)) buf_s(b, "<small class=\"draw-tag\">Draw</small>");
        if (stop(t)) buf_s(b, "<small>End</small>");
        buf_f(b, "</span><span class=\"chance\"><i style=\"width:%.3f%%\"></i>", p * 100);
        percentage(b, p);
        buf_s(b, "</span><span>");
        if (json_get(t, "adjusted")) percentage(b, json_num(json_get(t, "adjusted"), 0));
        else buf_s(b, "—");
        buf_s(b, "</span><span>");
        if (filtered) percentage(b, json_num(json_get(t, "filtered"), 0));
        buf_s(b, "</span></button>");
        if (!stop(t))
            buf_f(b, "<button class=\"btn\" data-a=\"explore\" data-v=\"peek-%d\"%s>%s</button>", i, disabled,
                  lab->pending && lab->preview == i ? "…" : "Preview");
        buf_s(b, "</div>");
        if (i < lab->nbranches && lab->branches[i]) {
            buf_s(b, "<div class=\"branch\"><b>");
            buf_esc(b, piece(t));
            buf_s(b, "</b>");
            buf_esc(b, lab->branches[i]);
            buf_s(b, "</div>");
        }
    }
    pager(b, offset, shown, total);
    buf_s(b, "<p class=\"mu\">␣ space · ↵ newline · Preview follows the most likely path for up to six more tokens.</p></section>");
}

static void expert_map(buf *b, const jval *rows) {
    if (!rows || !rows->len) return;
    int active = selected_layer < (int)rows->len ? selected_layer : 0;
    const jval *row = json_at(rows, active);
    const jval *ids = json_get(row, "ids"), *weights = json_get(row, "weights");
    if (!ids || !weights) return;
    buf_f(b, "<details class=\"lab-router\" data-k=\"lab-router\"><summary>Expert routing · %d layers · %d of %d experts per layer</summary>"
          "<p>Each bar shows how much probability the router assigned to the selected experts for the last input token. Select a layer to inspect its weights.</p>"
          "<div class=\"lab-layers\" role=\"group\" aria-label=\"Router probability by layer\">",
          (int)rows->len, (int)ids->len, (int)json_int(json_get(frame(), "experts_per_layer"), 0));
    int l = 0;
    for (const jval *r = rows->child; r; r = r->next, l++) {
        double mass = json_num(json_get(r, "mass"), 0) * 100;
        buf_f(b, "<button data-a=\"explore\" data-v=\"layer-%d\" aria-pressed=\"%s\" title=\"Layer %d · %.2f%%\""
              " aria-label=\"Layer %d, %.2f%%\"><i style=\"height:%.2f%%\"></i></button>",
              l, active == l ? "true" : "false", l+1, mass, l+1, mass, mass);
    }
    buf_f(b, "</div><div class=\"lab-line\"><b>Layer %d</b><span>Selected mass %.2f%%</span></div>"
          "<div class=\"lab-weights\">", active+1, json_num(json_get(row, "mass"), 0)*100);
    const jval *weight = weights->child;
    for (const jval *id = ids->child; id && weight; id = id->next, weight = weight->next) {
        double pct = 100 * json_num(weight, 0);
        buf_f(b, "<div><b>#%d</b> %.1f%%<i style=\"width:%.3f%%\"></i></div>", (int)json_int(id, 0), pct, pct);
    }
    buf_s(b, "</div><p>Weights are normalized within this layer’s selected group. Expert IDs are local to each layer.</p></details>");
}

static void uncertainty(buf *b) {
    if (!lab->depth) return;
    double peak = 1;
    for (int i = 0; i <= lab->depth; i++) {
        double v = json_num(json_get(lab->frames[i], "entropy_bits"), 0);
        if (v > peak) peak = v;
    }
    buf_s(b, "<svg class=\"lab-curve\" viewBox=\"0 0 100 22\" preserveAspectRatio=\"none\" role=\"img\" "
             "aria-label=\"Model entropy over this path\"><polyline fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.5\" "
             "vector-effect=\"non-scaling-stroke\" points=\"");
    for (int i = 0; i <= lab->depth; i++) {
        double bits = json_num(json_get(lab->frames[i], "entropy_bits"), 0);
        buf_f(b, "%.2f,%.2f ", i*100.0/lab->depth, 21 - 20*bits/peak);
    }
    buf_s(b, "\"/></svg>");
}

static void metrics(buf *b) {
    const jval *f = frame();
    int used = (int)json_int(json_get(f, "context"), 0);
    int limit = (int)json_int(json_get(f, "context_limit"), 0);
    int cached = (int)json_int(json_get(f, "cached_tokens"), -1);
    const jval *bits = json_get(f, "entropy_bits");
    if (!used && !bits && !json_get(f, "top_gap") && !json_get(f, "top5_mass")) return;
    buf_s(b, "<section class=\"lab-stats\">");
    if (used) {
        buf_f(b, "<div class=\"lab-line\"><b>Context · %d", used);
        if (limit >= used) buf_f(b, " / %d", limit);
        buf_s(b, " tokens</b>");
        if (limit >= used) buf_f(b, "<span>%d remaining</span>", limit-used);
        buf_s(b, "</div>");
        if (limit >= used)
            buf_f(b, "<progress aria-label=\"Context used\" value=\"%d\" max=\"%d\"></progress>", used, limit);
    }
    buf_s(b, "<div class=\"lab-breakdown\">");
    if (json_get(f, "prompt_tokens")) buf_f(b, "<span>%d prompt</span>", (int)json_int(json_get(f, "prompt_tokens"), 0));
    if (json_get(f, "reasoning_tokens")) {
        buf_f(b, "<span>%d reasoning</span><span>%d answer</span>",
              (int)json_int(json_get(f, "reasoning_tokens"), 0), (int)json_int(json_get(f, "answer_tokens"), 0));
    } else buf_f(b, "<span>%d generated</span>", lab->depth);
    if (cached >= 0) buf_f(b, "<span title=\"Input tokens reused when the scores were computed\">%d cached</span>", cached);
    buf_s(b, "</div><dl class=\"lab-readouts\">");
    if (bits) {
        buf_f(b, "<div title=\"Uncertainty across the full vocabulary. Higher values mean a wider spread.\"><dt>Model entropy</dt>"
              "<dd>%.2f bits</dd>", json_num(bits, 0));
        uncertainty(b);
        buf_f(b, "</div><div title=\"Uncertainty after temperature and all filters. Zero means one possible draw.\">"
              "<dt>Draw entropy</dt><dd>%.2f bits</dd></div>", json_num(json_get(f, "sample_entropy_bits"), 0));
    }
    if (json_get(f, "top_gap"))
        buf_f(b, "<div title=\"Probability difference between the two leading tokens, in percentage points\"><dt>Top 1 − Top 2</dt>"
              "<dd>%.2f pp</dd></div>", 100*json_num(json_get(f, "top_gap"), 0));
    if (json_get(f, "top5_mass"))
        buf_f(b, "<div title=\"Total probability of the five leading tokens before filters\"><dt>Top 5 mass</dt>"
              "<dd>%.2f%%</dd></div>", 100*json_num(json_get(f, "top5_mass"), 0));
    buf_s(b, "</dl>");
    expert_map(b, json_get(f, "routing"));
    buf_s(b, "</section>");
}

// Score the actual path, including overrides and stop tokens. Log probabilities
// stay attached to their original frames, so undo and branch changes are exact.
static void perplexity(buf *b) {
    double loss = 0;
    for (int i = 0; i < lab->depth; i++) {
        const jval *lp = json_get(lab->chosen[i], "logprob");
        if (!lp || lp->type != JNUM) return;
        if (lp->num < 0) loss -= lp->num;
    }
    buf_s(b, "<div class=\"lab-ppl\" title=\"Perplexity of selected tokens using model probabilities before sampling. "
             "Lower values mean the sequence was more predictable. The prompt is excluded.\">Perplexity <b>");
    if (lab->depth) {
        double ppl = exp(loss / lab->depth);
        if (ppl >= 1e6) buf_f(b, "%.3g", ppl);
        else buf_f(b, "%.2f", ppl);
        buf_f(b, "</b> · %d token%s", lab->depth, lab->depth == 1 ? "" : "s");
    } else buf_s(b, "—</b> · Select a token to start");
    buf_s(b, "</div>");
}

void view_explore(buf *b) {
    buf_s(b, "<div class=\"page explorer\"><div class=\"lab-model\"><b>");
    buf_esc(b, json_str(json_get(S.st, "model_id"), ""));
    buf_s(b, "</b> · ");
    const char *engine = json_str(json_get(S.st, "inference_engine"), "");
    buf_esc(b, engine);
    buf_s(b, "</div>");
    if (!strcmp(engine, "external")) {
        buf_s(b, "<p>Choose a catalog engine in Settings to explore its tokens.</p></div>");
        return;
    }
    if (!lab->frames[0] && !lab->pending) {
        buf_s(b, "<section data-form=\"prefix\"><h3>Start an exploration</h3>");
        if (supports_reasoning()) {
            buf_s(b, "<label>Generation mode<select name=\"mode\">");
            for (int i = 0; i < MODES; i++)
                buf_f(b, "<option value=\"%d\"%s>%s</option>", i, i == mode() ? " selected" : "", modes[i]);
            buf_s(b, "</select></label><p class=\"mu\">Raw prefix continues your text. Reasoning on and off use the model’s chat template. You can compare all three paths.</p>");
        } else buf_s(b, "<p class=\"mu\">Raw completion. This model has no supported reasoning switch.</p>");
        buf_s(b, "<label>Prompt<textarea name=\"prompt\" rows=\"4\" maxlength=\"8192\" placeholder=\"The capital of Italy is\">");
        buf_esc(b, prefix ? prefix : "");
        buf_s(b, "</textarea></label><button class=\"btn primary\" data-a=\"explore\" data-v=\"start\">Inspect next token</button></section></div>");
        return;
    }
    if (supports_reasoning()) {
        buf_s(b, "<div class=\"lab-modes\" role=\"group\" aria-label=\"Generation mode\">");
        for (int i = 0; i < MODES; i++)
            buf_f(b, "<button data-a=\"explore\" data-v=\"mode-%d\" aria-pressed=\"%s\"%s>%s</button>",
                  i, mode() == i ? "true" : "false", lab->pending && !lab->refresh ? " disabled" : "", modes[i]);
        buf_s(b, "</div>");
    }
    buf_s(b, "<section><div class=\"lab-line\"><h3>Generation</h3>");
    if (mode() != RAW && frame()) {
        bool thinking = !strcmp(json_str(json_get(frame(), "phase"), ""), "reasoning");
        buf_s(b, thinking ? "<b class=\"lab-thought\">Reasoning</b>" : "<b class=\"lab-answer\">Answer</b>");
    }
    buf_s(b, "</div><div class=\"generated\" data-s=\"generation\"><span>");
    buf_esc(b, prefix);
    buf_s(b, "</span>");
    if (mode() != RAW) buf_s(b, "<br>");
    bool thinking = mode() == THINK;
    if (thinking) buf_s(b, "<span class=\"lab-thought\">");
    for (int i = 0; i < lab->depth; i++) {
        const char *text = piece(lab->chosen[i]);
        if (thinking && !strcmp(text, "</think>")) {
            buf_s(b, "</span><br>");
            thinking = false;
        } else if (!stop(lab->chosen[i])) buf_esc(b, text);
    }
    if (thinking) buf_s(b, "</span>");
    buf_s(b, "</div>");
    if (lab->depth) {
        buf_s(b, "<div class=\"token-trail\" data-s=\"tokens\">");
        for (int i = 0; i < lab->depth; i++) {
            buf_f(b, "<button title=\"Rewind before this token\" data-a=\"explore\" data-v=\"back-%d\"%s%s>", i,
                  sampled(lab->chosen[i]) ? "" : " class=\"forced\"", lab->pending && !lab->refresh ? " disabled" : "");
            label(b, lab->chosen[i]);
            buf_s(b, "</button>");
        }
        buf_s(b, "</div><small class=\"mu\">Select any token to rewind. Amber marks manual overrides.</small>");
    }
    if (lab->depth || frame()) perplexity(b);
    if (!lab->ended && options()) controls(b);
    buf_s(b, "</section><div id=\"lab-results\">");
    view_candidates(b);
    buf_s(b, "</div>");
    if (!strcmp(engine, "ollama")) buf_s(b, "<p class=\"mu\">Ollama re-tokenizes the selected text at each step. Token boundaries can change.</p>");
    buf_s(b, "</div>");
}

void view_candidates(buf *b) {
    buf_s(b, "<div class=\"abtn\">");
    if (lab->playing) buf_s(b, "<button class=\"btn primary\" data-a=\"explore\" data-v=\"pause\">Pause</button>");
    else if (!lab->pending && next_token()) buf_s(b, "<button class=\"btn primary\" data-a=\"explore\" data-v=\"next\">Next token</button>"
        "<button class=\"btn\" data-a=\"explore\" data-v=\"play\">Auto</button>");
    if (json_get(frame(), "end_reasoning") && !lab->pending)
        buf_s(b, "<button class=\"btn\" data-a=\"explore\" data-v=\"end-reasoning\" title=\"Insert the closing token and start the answer\">End reasoning</button>");
    if (lab->depth && !lab->pending) buf_f(b, "<button class=\"btn\" data-a=\"explore\" data-v=\"back-%d\">Undo</button>", lab->depth-1);
    buf_s(b, "<button class=\"btn\" data-a=\"explore\" data-v=\"reset\">New prompt</button>");
    if (lab->pending) buf_s(b, "<span role=\"status\" class=\"mu\">Computing…</span>");
    else if (lab->ended) buf_s(b, lab->depth == LIMIT ? "256-token limit" : "End of generation");
    buf_s(b, "</div>");
    if (options() && options()->child) {
        metrics(b);
        alternatives(b);
    }
}
