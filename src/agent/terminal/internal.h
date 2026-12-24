#ifndef ASTERISM_INTERNAL_TERM_H
#define ASTERISM_INTERNAL_TERM_H

#include "../cli.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "../../json.h"
#include "../hclient.h"
#include "../os.h"

#define DIM "\x1b[2m"
#define BOLD "\x1b[1m"
#define RED "\x1b[31m"
#define GREEN "\x1b[32m"
#define YELLOW "\x1b[33m"
#define RESET "\x1b[0m"
#define ARGS_SHOWN 400   // how much of a tool call's arguments is shown while it is written

typedef struct {
    char url[512], auth[300];
    char sid[32], project[32], listed[20][32];
    volatile int interrupt;
    bool tty;
} terminal_state;
extern terminal_state terminal;

// cli.c
jval *term_api(const char *method, const char *path, const char *body);
char *term_body_of(const char *k1, const char *v1, const char *k2, const char *v2);

// stream.c
void term_follow_turn(uint64_t seq, bool goal);

// commands.c
bool term_send_message(const char *text, const char *files_json, bool goal);
void term_help(void);
void term_show_session(void);
void term_list_sessions(void);
bool term_pick_project(const char *name);
void term_list_projects(void);
void term_undo(void);
void term_set_field(const char *key, const char *value);
void term_attach(const char *path, char **files);

#endif
