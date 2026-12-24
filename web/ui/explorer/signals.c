// Show expert routing, entropy and perplexity at the selected position.
#include "internal.h"

static void expert_map(buf *b, const jval *rows) {
    if (!rows || !rows->len) return;
    int active = explorer_layer < (int)rows->len ? explorer_layer : 0;
    const jval *row = json_at(rows, active);
    const jval *ids = json_get(row, "ids"), *weights = json_get(row, "weights");
    if (!ids || !weights) return;
    buf_f(b, "<details class=\"lab-router\" data-k=\"lab-router\"><summary>Expert routing · %d layers · %d of %d experts per layer</summary>"
          "<p>Each bar shows how much probability the router assigned to the selected experts for the last input token. Select a layer to inspect its weights.</p>"
          "<div class=\"lab-layers\" role=\"group\" aria-label=\"Router probability by layer\">",
          (int)rows->len, (int)ids->len, (int)json_int(json_get(explorer_frame(), "experts_per_layer"), 0));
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

void explorer_metrics(buf *b) {
    const jval *f = explorer_frame();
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
void explorer_perplexity(buf *b) {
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
