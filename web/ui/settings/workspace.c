// Project management shortcuts and defaults for new conversations.
#include <string.h>

#include "sections.h"

void settings_workspace(buf *b) {
    const jval *projects = json_get(S.st, "projects");
    if (projects && projects->len) {
        buf_s(b, "<section><h3>Projects</h3>");
        for (const jval *p = projects->child; p; p = p->next) {
            const char *id = json_str(json_get(p, "id"), "");
            buf_s(b, "<div class=\"manage-row\"><span>");
            buf_esc(b, json_str(json_get(p, "name"), ""));
            buf_s(b, "</span><button class=\"btn\" data-a=\"project-edit\" data-v=\"");
            buf_esc(b, id);
            buf_s(b, "\">Edit</button>");
            if (strcmp(id, "chat")) {
                buf_s(b, "<button class=\"btn danger\" data-a=\"project-del\" data-v=\"");
                buf_esc(b, id);
                buf_s(b, "\">Delete project</button>");
            }
            buf_s(b, "</div>");
        }
        buf_s(b, "</section>");
    }
    buf_s(b, "<section data-form=\"defaults\">");
    help_heading(b, "defaults");
    buf_s(b, "<label>Permissions");
    select_mode(b, "name=\"mode\"", setting("mode"));
    buf_s(b, "</label><label>Thinking");
    select_effort(b, "name=\"effort\"", setting("effort"));
    buf_f(b, "</label><label>Context<input name=\"context\" type=\"number\" min=\"4096\" step=\"1024\" value=\"%lld\">"
             "</label>"
             "<div class=\"abtn\"><button class=\"btn primary\" data-a=\"settings-save\" data-submit>Save</button></div>"
             "</section>",
          (long long)json_int(json_get(json_get(S.st, "settings"), "context"), 32768));
}
