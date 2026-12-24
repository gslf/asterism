// Draw sampling controls, candidate tokens and pagination.
#include "internal.h"

void explorer_label(buf *b, const jval *t) {
    const char *p = explorer_piece(t);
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

void explorer_controls(buf *b) {
    buf_s(b, "<div class=\"lab-tuning\" data-form=\"lab-tuning\">");
    knob(b, "temperature", "Temperature", lab->live.temperature, 2);
    knob(b, "min_p", "Min P", lab->live.min_p, 1);
    buf_s(b, "<button class=\"btn\" data-a=\"explore\" data-v=\"defaults\">Use settings</button></div>");
}

static void pager(buf *b, int offset, int shown, int total) {
    if (!offset && shown == total) return;
    const char *prev = !offset || lab->pending ? " disabled" : "";
    const char *next = offset + shown >= total || lab->pending ? " disabled" : "";
    int size = (int)json_int(json_get(explorer_frame(), "page_size"), shown);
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

void explorer_alternatives(buf *b) {
    bool filtered = json_get(explorer_options()->child, "filtered") != NULL;
    int offset = (int)json_int(json_get(explorer_frame(), "offset"), 0);
    int shown = (int)explorer_options()->len;
    int total = (int)json_int(json_get(explorer_frame(), "total"), shown);
    bool partial = json_bool(json_get(explorer_frame(), "partial"), false);
    buf_f(b, "<section class=\"distribution\"><div class=\"lab-head\"><h3>Next token · %d</h3>"
          "<strong aria-live=\"polite\">%d%s match Min P</strong></div>", lab->depth + 1, total, partial ? "+" : "");
    if (partial) buf_s(b, "<p class=\"lab-limit\">Ollama returns up to 20 alternatives. More may pass Min P.</p>");
    if (filtered) {
        buf_f(b, "<p class=\"mu\">Top K %d and Top P %.3g leave %d for the draw. You can choose any listed token.</p>",
              (int)json_int(json_path(S.st, "settings.top_k"), 20), json_num(json_path(S.st, "settings.top_p"), .95),
              (int)json_int(json_get(explorer_frame(), "draw_count"), shown));
    }
    if (json_get(explorer_frame(), "draw")) {
        int rank = (int)json_int(json_get(explorer_frame(), "draw_rank"), 0);
        buf_f(b, "<button class=\"btn\" data-a=\"explore\" data-v=\"page-%d\"%s>Show draw · #%d ",
              rank, lab->pending ? " disabled" : "", rank+1);
        explorer_label(b, json_get(explorer_frame(), "draw"));
        buf_s(b, "</button>");
    }
    pager(b, offset, shown, total);
    buf_s(b, "<div class=\"token-row captions\"><span>Token</span><span>Model</span>"
             "<span title=\"After temperature and Min P\">Adjusted</span>");
    buf_s(b, filtered ? "<span>Final</span>" : "<span></span>");
    buf_s(b, "<span></span></div>");
    int i = 0;
    for (const jval *t = explorer_options()->child; t; t = t->next, i++) {
        double p = json_num(json_get(t, "prob"), 0);
        const char *disabled = lab->pending ? " disabled" : "";
        buf_f(b, "<div class=\"token-row%s\"><button class=\"alternative\" data-a=\"explore\" data-v=\"pick-%d\"%s>"
                 "<span class=\"piece\">", explorer_sampled(t) ? " drawn" : "", i, disabled);
        buf_f(b, "<small>%d</small><code>", offset+i+1);
        explorer_label(b, t);
        buf_s(b, "</code>");
        int id = (int)json_int(json_get(t, "id"), -1);
        if (id >= 0) buf_f(b, "<small>#%d</small>", id);
        if (explorer_sampled(t)) buf_s(b, "<small class=\"draw-tag\">Draw</small>");
        if (explorer_stop(t)) buf_s(b, "<small>End</small>");
        buf_f(b, "</span><span class=\"chance\"><i style=\"width:%.3f%%\"></i>", p * 100);
        percentage(b, p);
        buf_s(b, "</span><span>");
        if (json_get(t, "adjusted")) percentage(b, json_num(json_get(t, "adjusted"), 0));
        else buf_s(b, "—");
        buf_s(b, "</span><span>");
        if (filtered) percentage(b, json_num(json_get(t, "filtered"), 0));
        buf_s(b, "</span></button>");
        if (!explorer_stop(t))
            buf_f(b, "<button class=\"btn\" data-a=\"explore\" data-v=\"peek-%d\"%s>%s</button>", i, disabled,
                  lab->pending && lab->preview == i ? "…" : "Preview");
        buf_s(b, "</div>");
        if (i < lab->nbranches && lab->branches[i]) {
            buf_s(b, "<div class=\"branch\"><b>");
            buf_esc(b, explorer_piece(t));
            buf_s(b, "</b>");
            buf_esc(b, lab->branches[i]);
            buf_s(b, "</div>");
        }
    }
    pager(b, offset, shown, total);
    buf_s(b, "<p class=\"mu\">␣ space · ↵ newline · Preview follows the most likely path for up to six more tokens.</p></section>");
}
