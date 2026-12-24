#ifndef ASTERISM_INTERNAL_THREAD_H
#define ASTERISM_INTERNAL_THREAD_H

#include <stdio.h>
#include <string.h>

#include "../text/fmt.h"
#include "../text/md.h"
#include "../views/views.h"

// thread.c
const char *thread_role_of(const jval *m);

// tools.c
bool thread_is_image(const char *path);
void thread_files_url(buf *b, const char *name);

// changes.c
bool thread_is_goal(const jval *m);
bool thread_starts_turn(const jval *m);
void thread_changes_at(buf *b, int k, bool last);

#endif
