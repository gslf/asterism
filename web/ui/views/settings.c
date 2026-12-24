// Keep category names aligned with the settings tabs in index.html.
#include "../settings/sections.h"

void view_settings(buf *b) {
    buf_s(b, "<div class=\"page settings\"><div data-category=\"model\">");
    settings_model(b);
    buf_s(b, "</div><div data-category=\"workspace\">");
    settings_workspace(b);
    buf_s(b, "</div><div data-category=\"tools\">");
    settings_tools(b);
    buf_s(b, "</div><div data-category=\"access\">");
    settings_access(b);
    buf_s(b, "</div><div data-category=\"system\">");
    settings_system(b);
    buf_s(b, "</div></div>");
}
