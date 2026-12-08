// The message box: the files attached to the next message, the text, permissions, thinking, send and stop.
// The text area is drawn only when the box is drawn whole, so what the user types survives the other updates.
#include <string.h>

#include "../text/fmt.h"
#include "views.h"

void view_attach(buf *b) {
    for (int i = 0; i < S.npicks; i++) {
        const pick *p = &S.picks[i];
        static const char *CLASS[] = {"up", "up", "", "fail"};
        static const char *STATE[] = {"waiting", "uploading…", "", "failed"};
        buf_f(b, "<span class=\"chip %s\">📄 ", CLASS[p->state]);
        buf_esc(b, p->name);
        buf_s(b, " <small>");
        if (p->state == P_READY) fmt_size(b, p->size);
        else buf_s(b, STATE[p->state]);
        buf_s(b, "</small><button data-a=\"unattach\" data-v=\"");
        buf_esc(b, p->name);
        buf_s(b, "\" title=\"Remove\">✕</button></span>");
    }
}

void view_controls(buf *b) {
    buf_s(b, "<div class=\"opts\"><button class=\"icon\" data-a=\"attach\" title=\"Attach files\">📎</button>");
    select_mode(b, "data-a=\"mode\" title=\"Permissions: what may run without asking you\"", cur_value("mode"));
    select_effort(b, "data-a=\"effort\" title=\"How much the model thinks before answering\"", cur_value("effort"));
    buf_s(b, "</div>");
    if (S.busy) buf_s(b, "<button class=\"send stop\" data-a=\"stop\">Stop</button>");
    else buf_s(b, "<button class=\"send\" data-a=\"send\">Send</button>");
}

void view_composer(buf *b) {
    if (S.view != V_CHAT) return;
    buf_s(b, "<div class=\"box\" data-form=\"composer\"><div class=\"chips\" id=\"attach\">");
    view_attach(b);
    buf_s(b, "</div><textarea id=\"input\" name=\"text\" rows=\"1\" placeholder=\"Message ⁂ asterism…\"></textarea>"
             "<div class=\"row\" id=\"controls\">");
    view_controls(b);
    buf_s(b, "</div></div>");
}
