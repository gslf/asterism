// Drawing what changed. Actions and events only mark regions in S.dirty; after each call from the page,
// render_flush draws those regions again, each as one string of HTML for app.js to put in place.
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "js.h"
#include "views/views.h"

void draw(const char *id, const buf *html, bool append) {
    js_render(id, (int)strlen(id), buf_str(html), (int)html->n, append);
}

void redraw_message(int k) {
    if (k < 0) return;
    for (int i = 0; i < S.nredraw; i++) if (S.redraw[i] == k) return;
    if (S.nredraw < MAX_REDRAW) S.redraw[S.nredraw++] = k;
    else S.dirty |= R_HIST;
}

static void region(buf *b, const char *id, void (*fn)(buf *)) {
    buf_clear(b);
    fn(b);
    draw(id, b, false);
}

// the messages: all again, or only the blocks that changed and the new ones at the end
static void history(buf *b, unsigned d) {
    if ((d & R_HIST) || S.append_from == 0) { region(b, "hist", view_hist); return; }
    char id[16];
    for (int i = 0; i < S.nredraw; i++) {
        if (S.append_from >= 0 && S.redraw[i] >= S.append_from) continue;   // drawn below anyway
        buf_clear(b);
        view_message(b, S.redraw[i]);
        snprintf(id, sizeof(id), "m%d", S.redraw[i]);
        draw(id, b, false);
    }
    if (S.append_from > 0) {
        buf_clear(b);
        for (int k = S.append_from; k < S.nmsgs; k++) view_block(b, k);
        draw("hist", b, true);
    }
}

void render_flush(void) {
    const unsigned d = S.dirty;
    S.dirty = 0;
    buf b = {0};
    if (d & R_SIDE) region(&b, "side", view_side);
    else if (d & R_CARD) region(&b, "card", view_card);
    if ((d & R_DOWNLOADS) && S.view != V_SETTINGS && !(d & R_SIDE)) region(&b, "side-downloads", view_downloads);
    if (d & R_HEAD) {
        region(&b, "head", view_head);
        region(&b, "foot", view_foot);
    }
    if (d & R_VIEW) region(&b, "view", view_main);   // the chat view draws its messages and live area in it
    else if (S.view == V_CHAT && !S.loading) {
        history(&b, d);
        if (d & R_LIVE) region(&b, "live", view_live);
        else if (d & R_STATUS) region(&b, "lstat", view_status);
    }
    if (S.view == V_API && (d & R_API) && !(d & R_VIEW)) region(&b, "api-status", view_api_status);
    if (S.view == V_EXPLORE && (d & R_EXPLORE) && !(d & R_VIEW)) region(&b, "lab-results", view_candidates);
    if (S.view == V_SETTINGS && (d & R_UPDATES) && !(d & R_VIEW)) region(&b, "updates", view_updates);
    if (S.view == V_SETTINGS && (d & R_DOWNLOADS) && !(d & R_VIEW)) region(&b, "downloads", view_downloads);
    if (S.view == V_SEARCH && (d & R_FOUND) && !(d & R_VIEW)) region(&b, "found", view_found);
    if (d & (R_PLAN | R_VIEW)) region(&b, "plan", view_plan);
    if (d & R_COMPOSER) region(&b, "composer", view_composer);
    else if (S.view == V_CHAT) {
        if (d & R_CONTROLS) region(&b, "controls", view_controls);
        if (d & R_ATTACH) region(&b, "attach", view_attach);
    }
    if (d & R_MODAL) region(&b, "modal", view_modal);
    else if (d & R_MERR) region(&b, "merr", view_modal_err);
    if (d & R_TOASTS) region(&b, "toasts", view_toasts);
    S.nredraw = 0;
    S.append_from = -1;
    buf_free(&b);
}
