#ifndef ASTERISM_INTERNAL_UI_H
#define ASTERISM_INTERNAL_UI_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../app.h"
#include "../js.h"
#include "../net.h"
#include "../text/fmt.h"

// state.c
void ui_reopen_chat(void);

// load.c
void ui_on_state(int status, jval **body, intptr_t fresh);

// monitor.c
void ui_poll_diag(void);

// timers.c
void ui_poll_readiness(void);

#endif
