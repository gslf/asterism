// Helpers shared by the open session, request handlers and upload queue.
#ifndef UI_SESSION_INTERNAL_H
#define UI_SESSION_INTERNAL_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../app.h"
#include "../js.h"
#include "../net.h"

void session_snapshot(jval *root);
void session_url(buf *b, const char *what);
void session_sent(int status, jval **body, intptr_t arg);

#endif
