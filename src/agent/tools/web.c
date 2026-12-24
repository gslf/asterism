// Dispatch web tools and render pages in a headless browser.
#define _GNU_SOURCE
#include "web/internal.h"

// Chromium or Chrome, found in PATH; NULL when there is none
static const char *browser(void) {
    static const char *names[] = {"chromium", "chromium-browser", "google-chrome", "google-chrome-stable", "microsoft-edge"};
    static char found[1024];
    const char *path = getenv("PATH");
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        for (const char *p = path ? path : ""; *p;) {
            const size_t n = strcspn(p, ":");
            snprintf(found, sizeof(found), "%.*s/%s", (int)n, p, names[i]);
            if (n && access(found, X_OK) == 0) return found;
            p += n + (p[n] == ':');
        }
    return NULL;
}

// The address to open: http(s) as it is; a path (or file://) becomes a file:// address, absolute in *abs.
static char *page_address(const tool_ctx *c, const char *url, char **abs) {
    *abs = NULL;
    if (!strncasecmp(url, "http://", 7) || !strncasecmp(url, "https://", 8)) return strdup(url);
    *abs = tool_path(c, !strncasecmp(url, "file://", 7) ? url + 7 : url);
    return tool_printf("file://%s", *abs);
}

tool_risk risk_web(const tool_ctx *c, const jval *a) {
    const char *action = arg_str(a, "action", "");
    if (strcmp(action, "render") && strcmp(action, "screenshot")) return RISK_EXEC;
    char *abs;
    char *addr = page_address(c, arg_str(a, "url", ""), &abs);
    const bool local = abs && tool_inside(c, abs);   // a page of the work folder: only read
    free(addr);
    free(abs);
    return local ? RISK_READ : RISK_EXEC;
}

// Run the browser on the page with the flags given (its error output is dropped: Chromium writes notes there).
static int run_browser(const tool_ctx *c, const char *const *flags, int nflags, const char *addr, os_result *r) {
    const char *bin = browser();
    if (!bin) {
        memset(r, 0, sizeof(*r));
        r->out = tool_printf("no Chromium or Chrome is installed");
        return -1;
    }
    char *profile = store_temp_dir(c->session);
    if (!profile) {
        memset(r, 0, sizeof(*r));
        r->out = strdup("cannot create a temporary browser profile");
        return -1;
    }
    char *pflag = tool_printf("--user-data-dir=%s", profile);
    const char *argv[32] = {bin, "--headless", "--disable-gpu", "--no-first-run", "--no-default-browser-check",
                            "--disable-extensions", pflag, "--virtual-time-budget=8000"};
    int k = 8;
    for (int i = 0; i < nflags && k < 30; i++) argv[k++] = flags[i];
    argv[k++] = addr;
    argv[k] = NULL;
    const int rc = os_run_quiet((char *const *)argv, NULL, 90, 24 << 20, c->cancel, r);
    os_rmtree(profile);
    free(profile);
    free(pflag);
    return rc;
}

static char *render(const tool_ctx *c, const char *url, bool *ok) {
    char *abs;
    char *addr = page_address(c, url, &abs);
    free(abs);
    const char *flags[] = {"--dump-dom"};
    os_result r;
    char *res;
    if (run_browser(c, flags, 1, addr, &r) != 0) res = tool_printf("error: %s", r.out);
    else if (r.status != 0 || !r.out_len) res = tool_printf("error: the browser could not load %s (exit %d)", addr, r.status);
    else {
        char *text = html_to_text(r.out);
        char *what = tool_printf("Page %s, after its scripts ran", addr);
        res = web_page_result(what, text, ok);
        free(what);
        free(text);
    }
    os_result_free(&r);
    free(addr);
    return res;
}

static char *screenshot(const tool_ctx *c, const char *url, int width, int height, bool *ok) {
    if (width < 200 || width > 4000) width = 1280;
    if (height < 200 || height > 8000) height = 800;
    char *abs;
    char *addr = page_address(c, url, &abs);
    free(abs);
    os_mkdirs(c->files_dir);
    char *path = tool_printf("%s/screenshot-%lld.png", c->files_dir, (long long)(os_time() * 1000));
    char *shot = tool_printf("--screenshot=%s", path), *size = tool_printf("--window-size=%d,%d", width, height);
    const char *flags[] = {"--hide-scrollbars", size, shot};
    os_result r;
    char *res;
    remove(path);
    if (run_browser(c, flags, 3, addr, &r) != 0) res = tool_printf("error: %s", r.out);
    else if (os_size(path) <= 0) res = tool_printf("error: the browser could not take the picture of %s", addr);
    else {
        res = tool_printf("Saved the picture of %s (%dx%d) as %s", addr, width, height, path);
        tool_set_picture(c, path);
        *ok = true;
    }
    os_result_free(&r);
    free(addr);
    free(shot);
    free(size);
    free(path);
    return res;
}

char *tool_web(const tool_ctx *c, const jval *a, bool *ok) {
    const char *action = arg_str(a, "action", "");
    const char *url = arg_str(a, "url", "");
    if (!strcmp(action, "search")) return web_search(c, arg_str(a, "query", ""), ok);
    if (strcmp(action, "fetch") && strcmp(action, "render") && strcmp(action, "screenshot"))
        return tool_printf("error: action must be search, fetch, render or screenshot");
    if (!*url) return tool_printf("error: url is missing");
    if (!strcmp(action, "fetch")) return web_fetch(c, url, ok);
    if (!strcmp(action, "render")) return render(c, url, ok);
    return screenshot(c, url, (int)arg_int(a, "width", 1280), (int)arg_int(a, "height", 800), ok);
}
