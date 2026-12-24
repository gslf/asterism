#ifndef ASTERISM_INTERNAL_TGCMD_H
#define ASTERISM_INTERNAL_TGCMD_H

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "../asters.h"
#include "../events.h"
#include "../os.h"
#include "../run.h"
#include "../store.h"
#include "../telegram_cmd.h"
#include "../tools/tools.h"

#define MAX_PENDING 8    // files waiting for the next message
#define MAX_ASKS 32      // approval messages waiting for an answer

typedef struct {
    pthread_mutex_t mu;
    char mirror[32];  // Session started from Telegram.
    char pending[MAX_PENDING][256];
    int npending;
} telegram_state;
extern telegram_state bot;

// commands.c
void tgcmd_say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
bool tgcmd_current(session_info *s);
void tgcmd_new(const char *arg);
void tgcmd_sessions(void);
void tgcmd_use(const char *arg);
void tgcmd_projects(void);
void tgcmd_project(const char *arg);
void tgcmd_mode(const char *arg);
void tgcmd_status(void);
void tgcmd_asters(void);
void tgcmd_goal(const char *text, const char *arg);

#endif
