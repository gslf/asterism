// The message box: the files attached to the next message, the text, permissions, thinking, send and stop.
// The text area is drawn only when the box is drawn whole, so what the user types survives the other updates.
#include <string.h>

#include "../text/fmt.h"
#include "views.h"

void view_attach(buf *b) {
    if (S.edit_at >= 0) buf_s(b, "<span class=\"chip edit\">✎ Editing <button data-a=\"edit\" data-v=\"-1\" title=\"Cancel\">✕</button></span>");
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
    select_mode(b, "data-a=\"mode\"", cur_value("mode"));
    select_effort(b, "data-a=\"effort\"", cur_value("effort"));
    buf_s(b, "</div>");
    buf_s(b, "<div class=\"acts\">");
    if (S.busy) buf_s(b, "<button class=\"send stop\" data-a=\"stop\">Stop</button>");
    buf_s(b, "<button class=\"send\" data-a=\"send\">Send</button></div>");   // while it works, the message steers it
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
