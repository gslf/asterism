// Each settings category draws only the sections inside its own tab.
#ifndef UI_SETTINGS_SECTIONS_H
#define UI_SETTINGS_SECTIONS_H

#include "../views/views.h"

void settings_model(buf *b);
void settings_workspace(buf *b);
void settings_tools(buf *b);
void settings_access(buf *b);
void settings_system(buf *b);

#endif
