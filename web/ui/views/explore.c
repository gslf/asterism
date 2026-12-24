// Render the prompt, selected token sequence and playback controls.
#include "../explorer/internal.h"

static const char *const modes[] = {"Raw prefix", "Reasoning off", "Reasoning on"};

void view_explore(buf *b) {
    buf_s(b, "<div class=\"page explorer\"><div class=\"lab-model\"><b>");
    buf_esc(b, json_str(json_get(S.st, "model_id"), ""));
    buf_s(b, "</b> · ");
    const char *engine = json_str(json_get(S.st, "inference_engine"), "");
    buf_esc(b, engine);
    buf_s(b, "</div>");
    if (S.setup) {
        buf_s(b, "<p>Wait for the model or activate one in Settings to explore tokens.</p></div>");
        return;
    }
    if (!strcmp(engine, "external")) {
        buf_s(b, "<p>Choose a catalog engine in Settings to explore its tokens.</p></div>");
        return;
    }
    if (!lab->frames[0] && !lab->pending) {
        buf_s(b, "<section data-form=\"prefix\"><h3>Start an exploration</h3>");
        if (explorer_supports_reasoning()) {
            buf_s(b, "<label>Generation mode<select name=\"mode\">");
            for (int i = 0; i < MODES; i++)
                buf_f(b, "<option value=\"%d\"%s>%s</option>", i, i == explorer_mode() ? " selected" : "", modes[i]);
            buf_s(b, "</select></label><p class=\"mu\">Raw prefix continues your text. Reasoning on and off use the model’s chat template. You can compare all three paths.</p>");
        } else buf_s(b, "<p class=\"mu\">Raw completion. This model has no supported reasoning switch.</p>");
        buf_s(b, "<label>Prompt<textarea name=\"prompt\" rows=\"4\" maxlength=\"8192\" placeholder=\"The capital of Italy is\">");
        buf_esc(b, explorer_prefix ? explorer_prefix : "");
        buf_s(b, "</textarea></label><button class=\"btn primary\" data-a=\"explore\" data-v=\"start\">Inspect next token</button></section></div>");
        return;
    }
    if (explorer_supports_reasoning()) {
        buf_s(b, "<div class=\"lab-modes\" role=\"group\" aria-label=\"Generation mode\">");
        for (int i = 0; i < MODES; i++)
            buf_f(b, "<button data-a=\"explore\" data-v=\"mode-%d\" aria-pressed=\"%s\"%s>%s</button>",
                  i, explorer_mode() == i ? "true" : "false", lab->pending && !lab->refresh ? " disabled" : "", modes[i]);
        buf_s(b, "</div>");
    }
    buf_s(b, "<section><div class=\"lab-line\"><h3>Generation</h3>");
    if (explorer_mode() != RAW && explorer_frame()) {
        bool thinking = !strcmp(json_str(json_get(explorer_frame(), "phase"), ""), "reasoning");
        buf_s(b, thinking ? "<b class=\"lab-thought\">Reasoning</b>" : "<b class=\"lab-answer\">Answer</b>");
    }
    buf_s(b, "</div><div class=\"generated\" data-s=\"generation\"><span>");
    buf_esc(b, explorer_prefix);
    buf_s(b, "</span>");
    if (explorer_mode() != RAW) buf_s(b, "<br>");
    bool thinking = explorer_mode() == THINK;
    if (thinking) buf_s(b, "<span class=\"lab-thought\">");
    for (int i = 0; i < lab->depth; i++) {
        const char *text = explorer_piece(lab->chosen[i]);
        if (thinking && !strcmp(text, "</think>")) {
            buf_s(b, "</span><br>");
            thinking = false;
        } else if (!explorer_stop(lab->chosen[i])) buf_esc(b, text);
    }
    if (thinking) buf_s(b, "</span>");
    buf_s(b, "</div>");
    if (lab->depth) {
        buf_s(b, "<div class=\"token-trail\" data-s=\"tokens\">");
        for (int i = 0; i < lab->depth; i++) {
            buf_f(b, "<button title=\"Rewind before this token\" data-a=\"explore\" data-v=\"back-%d\"%s%s>", i,
                  explorer_sampled(lab->chosen[i]) ? "" : " class=\"forced\"", lab->pending && !lab->refresh ? " disabled" : "");
            explorer_label(b, lab->chosen[i]);
            buf_s(b, "</button>");
        }
        buf_s(b, "</div><small class=\"mu\">Select any token to rewind. Amber marks manual overrides.</small>");
    }
    if (lab->depth || explorer_frame()) explorer_perplexity(b);
    if (!lab->ended && explorer_options()) explorer_controls(b);
    buf_s(b, "</section><div id=\"lab-results\">");
    view_candidates(b);
    buf_s(b, "</div>");
    if (!strcmp(engine, "ollama")) buf_s(b, "<p class=\"mu\">Ollama re-tokenizes the selected text at each step. Token boundaries can change.</p>");
    buf_s(b, "</div>");
}

void view_candidates(buf *b) {
    buf_s(b, "<div class=\"abtn\">");
    if (lab->playing) buf_s(b, "<button class=\"btn primary\" data-a=\"explore\" data-v=\"pause\">Pause</button>");
    else if (!lab->pending && explorer_next_token()) buf_s(b, "<button class=\"btn primary\" data-a=\"explore\" data-v=\"next\">Next token</button>"
        "<button class=\"btn\" data-a=\"explore\" data-v=\"play\">Auto</button>");
    if (json_get(explorer_frame(), "end_reasoning") && !lab->pending)
        buf_s(b, "<button class=\"btn\" data-a=\"explore\" data-v=\"end-reasoning\" title=\"Insert the closing token and start the answer\">End reasoning</button>");
    if (lab->depth && !lab->pending) buf_f(b, "<button class=\"btn\" data-a=\"explore\" data-v=\"back-%d\">Undo</button>", lab->depth-1);
    buf_s(b, "<button class=\"btn\" data-a=\"explore\" data-v=\"reset\">New prompt</button>");
    if (lab->pending) buf_s(b, "<span role=\"status\" class=\"mu\">Computing…</span>");
    else if (lab->ended) buf_s(b, lab->depth == LIMIT ? "256-token limit" : "End of generation");
    buf_s(b, "</div>");
    if (explorer_options() && explorer_options()->child) {
        explorer_metrics(b);
        explorer_alternatives(b);
    }
}
