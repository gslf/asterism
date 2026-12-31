#ifndef ASTERISM_INTERNAL_CMD_H
#define ASTERISM_INTERNAL_CMD_H

#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "../agent/cli.h"
#include "../agent/model.h"
#include "../agent/os.h"
#include "../agent/store.h"
#include "../chat.h"
#include "../convert.h"
#include "../diag.h"
#include "../engine.h"
#include "../fetch.h"
#include "../desktop.h"
#include "../gguf.h"
#include "../quant.h"
#include "../server.h"
#include "../backend.h"
#include "../runtime.h"
#include "../hardware.h"
#include "../util.h"

typedef struct {
    asterism_opts eo;
    const char *host, *prompt, *api_key, *effort, *data_dir, *model_url;
    const char *engine, *model;
    const jval *entry;
    char dir[4096], path[4200];
    bool setup;
    settings saved;
    int port, ntok;
    float temp;
} cli;

// help.c
void cmd_usage(void);

// options.c
uint64_t cmd_parse_size(const char *s);
void cmd_parse_common(int argc, char **argv, cli *c);

// models.c
void cmd_dispatch_worker(const cli *c, int argc, char **argv);
void cmd_select_model(cli *c, const char *cmd);
void cmd_fetch_model(const cli *c);
int cmd_download(int argc, char **argv);

// generate.c
asterism_engine *cmd_open_local(cli *c);
int cmd_run(int argc, char **argv, bool bench);

// serve.c
int cmd_serve(int argc, char **argv);
int cmd_worker(int argc, char **argv);

// inspect.c
int cmd_convert(int argc, char **argv);
int cmd_dump(int argc, char **argv);
int cmd_info(int argc, char **argv);

#endif
