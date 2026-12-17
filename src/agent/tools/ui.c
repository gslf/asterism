// Feed a fixed driver followed by JSON. Never launch applications on the user's display.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __linux__
#include <unistd.h>
#endif

#include "../os.h"
#include "../sandbox.h"
#include "tools.h"

#ifndef __linux__
bool test_ui_available(const char *kind) { return false; }
char *tool_test_ui(const tool_ctx *c, const jval *a, bool *ok) {
    return tool_printf("error: isolated UI checks require Linux");
}
#else
bool test_ui_available(const char *kind) {
    if (!sandbox_ready() || !os_exists("/usr/bin/python3")) return false;
    if (!kind) return test_ui_available("web") || test_ui_available("tui") || test_ui_available("gui");
    if (!strcmp(kind, "web")) return os_exists("/usr/bin/chromium") && os_exists("/usr/bin/chromedriver");
    if (!strcmp(kind, "tui")) return os_exists("/usr/bin/tmux");
    return !strcmp(kind, "gui") && os_exists("/usr/bin/sway") && os_exists("/usr/bin/swaymsg") &&
           os_exists("/usr/bin/grim") && os_exists("/usr/bin/wtype") && os_exists("/usr/bin/tesseract");
}

char *tool_test_ui(const tool_ctx *c, const jval *a, bool *ok) {
    static const char driver[] = {
#embed "ui.py"
    };
    const char *kind = arg_str(a, "kind", "web");
    if (!test_ui_available(kind) || !c->workdir || tool_secret(c->workdir) || !strcmp(c->workdir, "/"))
        return tool_printf("error: isolated %.20s test unavailable in this project", kind);
    bool tui = !strcmp(kind, "tui"), web = !strcmp(kind, "web");
    const char *command = arg_str(a, "command", "");
    if (!web && (!*command || strlen(command) > 1024))
        return tool_printf("error: GUI/TUI require command (e.g. python3 app.py) with project-relative paths. End with expect:text.");
    long long width = arg_int(a, "width", tui ? 80 : 960), height = arg_int(a, "height", tui ? 24 : 640);
    if (width < (tui ? 20 : 240) || width > (tui ? 250 : 1920) ||
        height < (tui ? 6 : 240) || height > (tui ? 100 : 1920))
        return tool_printf("error: invalid viewport size");
    const jval *steps = json_get(a, "steps");
    jval *parsed = NULL;
    if (steps && steps->type == JSTR) steps = parsed = json_parse(steps->str, steps->len, NULL, 0);
    if (!steps || steps->type != JARR || !steps->len || steps->len > 48) {
        json_free(parsed);
        return tool_printf("error: steps must be an array of 1 to 48 strings");
    }
    if (c->inspection) *c->inspection = steps->len == 1 && !strcmp(json_str(steps->child, ""), "inspect");
    jw args;
    jw_init(&args);
    jw_obj(&args);
    jw_kstr(&args, "kind", kind);
    jw_kstr(&args, "root", c->workdir);
    jw_kstr(&args, "command", command);
    jw_kstr(&args, "path", arg_str(a, "path", "index.html"));
    jw_kint(&args, "width", width);
    jw_kint(&args, "height", height);
    jw_key(&args, "steps");
    jw_val(&args, steps);
    json_free(parsed);
    char *capture = NULL;
    if (!tui && arg_bool(a, "screenshot", false) && c->files_dir && c->picture) {
        capture = tool_printf("%s/ui-XXXXXX.png", c->files_dir);
        int fd = mkstemps(capture, 4);
        if (fd < 0) { free(capture); capture = NULL; }
        else close(fd);
    }
    jw_kbool(&args, "capture", capture != NULL);
    jw_obj_end(&args);
    char cmd[96];
    snprintf(cmd, sizeof(cmd), "import sys; exec(sys.stdin.buffer.read(%zu))", sizeof(driver));
    char *input = malloc(sizeof(driver) + args.len);
    memcpy(input, driver, sizeof(driver));
    memcpy(input + sizeof(driver), args.buf, args.len);
    char **box = sandbox_ui_argv(c->workdir, capture, cmd);
    os_result r;
    int rc = os_run(box, c->workdir, input, sizeof(driver) + args.len, 35, 4096, c->cancel, &r);
    sandbox_free(box);
    free(input);
    jw_free(&args);
    *ok = !rc && !r.cancelled && !r.timed_out && r.status == 0;
    if (capture) {
        if (os_size(capture) > 0 && os_size(capture) <= 8388608 && tool_picture_kind(capture))
            tool_set_picture(c, capture);
        else unlink(capture);
        free(capture);
    }
    char *out = tool_printf("%s%s", r.out, r.cancelled ? "stopped by the user" : r.timed_out ? "UI test timed out" : "");
    os_result_free(&r);
    return out;
}
#endif
