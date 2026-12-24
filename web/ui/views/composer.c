// The message box: the files attached to the next message, the text, permissions, thinking, send and stop.
// The text area is drawn only when the box is drawn whole, so what the user types survives the other updates.
#include <string.h>

#include "../text/fmt.h"
#include "views.h"

void view_attach(buf *b) {
    if (S.edit_at >= 0) buf_s(b, "<span class=\"chip edit\">Editing <button data-a=\"edit\" data-v=\"-1\" title=\"Cancel\" aria-label=\"Cancel edit\"><svg class=\"ico\"><use href=\"#i-x\"/></svg></button></span>");
    for (int i = 0; i < S.npicks; i++) {
        const pick *p = &S.picks[i];
        static const char *CLASS[] = {"up", "up", "", "fail"};
        static const char *STATE[] = {"waiting", "uploading…", "", "failed"};
        buf_f(b, "<span class=\"chip %s\"><svg class=\"ico\" aria-hidden=\"true\"><use href=\"#i-file\"/></svg>", CLASS[p->state]);
        buf_esc(b, p->name);
        buf_s(b, " <small>");
        if (p->state == P_READY) fmt_size(b, p->size);
        else buf_s(b, STATE[p->state]);
        buf_s(b, "</small><button data-a=\"unattach\" data-v=\"");
        buf_esc(b, p->name);
        buf_s(b, "\" title=\"Remove\" aria-label=\"Remove attachment\"><svg class=\"ico\"><use href=\"#i-x\"/></svg></button></span>");
    }
}

void view_controls(buf *b) {
    buf_s(b, "<div class=\"opts\"><button class=\"icon\" data-a=\"attach\" title=\"Attach files\" aria-label=\"Attach files\"><svg class=\"ico\"><use href=\"#i-clip\"/></svg></button>");
    select_mode(b, "aria-label=\"Permissions\" data-a=\"mode\"", cur_value("mode"));
    select_effort(b, "aria-label=\"Thinking effort\" data-a=\"effort\"", cur_value("effort"));
    buf_s(b, "</div>");
    buf_s(b, "<div class=\"acts\">");
    if (S.busy) buf_s(b, "<button class=\"send stop\" data-a=\"stop\">Stop</button>");
    buf_f(b, "<button class=\"send\" data-a=\"send\"%s>%s</button></div>",
          inference_available() ? "" : " disabled title=\"Waiting for a model. You can keep writing.\"",
          S.busy ? "Steer" : "Send");
}

void view_composer(buf *b) {
    buf_s(b, "<div class=\"box\" data-form=\"composer\"><div class=\"chips\" id=\"attach\">");
    view_attach(b);
    buf_s(b, "</div><textarea id=\"input\" name=\"text\" rows=\"1\" aria-label=\"Message\" placeholder=\"Message asterism…\"></textarea>"
             "<div class=\"row\" id=\"controls\">");
    view_controls(b);
    buf_s(b, "</div></div>");
}
