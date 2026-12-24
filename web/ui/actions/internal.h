// Action groups own their handlers. Only the dispatcher needs to know all groups.
#ifndef UI_ACTIONS_INTERNAL_H
#define UI_ACTIONS_INTERNAL_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../app.h"
#include "../js.h"
#include "../net.h"

typedef struct {
    const char *name;
    void (*fn)(const char *value, const jval *fields);
} action_entry;

extern const action_entry project_actions[], session_actions[], aster_actions[];
extern const action_entry settings_actions[], model_actions[], update_actions[];

const char *field(const jval *f, const char *name);
bool confirm(const char *q);
void url_id(buf *b, const char *base, const char *id, const char *tail);
void show_modal(modal_id m, const char *id);
void close_modal(void);
void on_saved(int status, jval **body, intptr_t open_new_project);
void on_done(int status, jval **body, intptr_t arg);
void on_settings(int status, jval **body, intptr_t arg);
void post_settings(jw *w, const char *done);

#endif
