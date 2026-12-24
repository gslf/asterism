// Form dialogs share field markup, error feedback and save/cancel controls.
#ifndef UI_DIALOGS_H
#define UI_DIALOGS_H

#include "views.h"

void open_dialog(buf *b, const char *form, const char *title);
void dialog_input(buf *b, const char *label, const char *name, const char *value, const char *placeholder,
                  const char *help, bool focus);
void close_dialog(buf *b, const char *save, const char *label, const char *del);
void view_project(buf *b);

#endif
