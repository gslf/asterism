// Documents: PDF, Word, Excel, PowerPoint and OpenDocument files. read_file reads them as text: PDF with pdftotext
// (poppler), the others with LibreOffice without a window (a spreadsheet as CSV, one block per sheet). write_file
// makes them: a text document (PDF, Word, OpenDocument, RTF) from HTML, a spreadsheet (Excel, OpenDocument) from
// CSV. LibreOffice runs with a profile of its own, one conversion at a time, so a LibreOffice the user has open is
// left alone.
#define _GNU_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "../os.h"
#include "../store.h"
#include "tools.h"

#define CONVERT_SECS 180

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

static const char *ext_of(const char *path) {
    const char *dot = strrchr(path, '.'), *slash = strrchr(path, '/');
    return dot && (!slash || dot > slash) ? dot + 1 : "";
}

static bool is(const char *ext, const char *list) {   // list: "a|b|c"
    for (const char *p = list; *p;) {
        const size_t n = strcspn(p, "|");
        if (strlen(ext) == n && !strncasecmp(ext, p, n)) return true;
        p += n + (p[n] == '|');
    }
    return false;
}

doc_kind doc_kind_of(const char *path) {
    const char *e = ext_of(path);
    if (is(e, "pdf")) return DOC_PDF;
    if (is(e, "docx|doc|odt|rtf")) return DOC_TEXT;
    if (is(e, "xlsx|xls|ods")) return DOC_SHEET;
    if (is(e, "pptx|ppt|odp")) return DOC_SLIDES;
    return DOC_NONE;
}

// Run a program with its error output dropped; *out is its output. False and *err when it did not run well.
static bool quiet_run(const tool_ctx *c, const char *const *args, char **out, char **err) {
    os_result r;
    if (os_run_quiet((char *const *)args, NULL, CONVERT_SECS, 64 << 20, c->cancel, &r) != 0) {
        *err = tool_printf("error: %s is not installed", args[0]);
        os_result_free(&r);
        return false;
    }
    if (r.status != 0) {
        *err = tool_printf("error: %s could not do it (exit %d)%s", args[0], r.status, r.cancelled ? ": stopped" : "");
        os_result_free(&r);
        return false;
    }
    *out = r.out;
    return true;
}

// LibreOffice converts file into the folder out, with the filter given (and the input filter, may be NULL)
static bool office(const tool_ctx *c, const char *in_filter, const char *to, const char *out, const char *file, char **err) {
    char *profile = tool_printf("-env:UserInstallation=file://%s/cache/office", store_root());
    char *infilter = in_filter ? tool_printf("--infilter=%s", in_filter) : NULL;
    const char *args[12];
    int k = 0;
    args[k++] = "soffice";
    args[k++] = profile;
    args[k++] = "--headless";
    if (infilter) args[k++] = infilter;
    args[k++] = "--convert-to";
    args[k++] = to;
    args[k++] = "--outdir";
    args[k++] = out;
    args[k++] = file;
    args[k] = NULL;
    char *text = NULL;
    pthread_mutex_lock(&g_mu);
    const bool ok = quiet_run(c, args, &text, err);
    pthread_mutex_unlock(&g_mu);
    free(text);
    free(profile);
    free(infilter);
    return ok;
}

static char *temp_dir(void) {
    char tmpl[] = "/tmp/asterism-doc-XXXXXX";
    return mkdtemp(tmpl) ? strdup(tmpl) : NULL;
}

static char *pdf_text(const tool_ctx *c, const char *abs, char **err) {
    const char *args[] = {"pdftotext", "-layout", "-enc", "UTF-8", abs, "-", NULL};
    char *out;
    if (!quiet_run(c, args, &out, err)) return NULL;
    return out;
}

char *doc_text(const tool_ctx *c, const char *abs, char **err) {
    const doc_kind k = doc_kind_of(abs);
    if (k == DOC_PDF) return pdf_text(c, abs, err);
    char *dir = temp_dir();
    if (!dir) { *err = tool_printf("error: cannot make a temporary folder"); return NULL; }
    char *text = NULL;
    if (k == DOC_SLIDES && office(c, NULL, "pdf", dir, abs, err)) {
        const char *slash = strrchr(abs, '/'), *dot = strrchr(abs, '.');
        char *pdf = tool_printf("%s/%.*s.pdf", dir, (int)(dot - slash - 1), slash + 1);
        text = pdf_text(c, pdf, err);
        free(pdf);
    } else if (k == DOC_SHEET &&
               office(c, NULL, "csv:Text - txt - csv (StarCalc):44,34,76,1,,0,false,true,false,false,false,-1", dir, abs, err)) {
        int n;
        char **names = os_list(dir, &n);   // NAME-SHEET.csv for each sheet
        text = strdup("");
        const char *slash = strrchr(abs, '/'), *dot = strrchr(abs, '.');
        const size_t base = (size_t)(dot - slash - 1) + 1;   // "NAME-"
        for (int i = 0; i < n; i++) {
            char *p = tool_printf("%s/%s", dir, names[i]);
            char *csv = os_read_file(p, NULL);
            const size_t len = strlen(names[i]);
            char *more = tool_printf("%s%s[sheet %.*s]\n%s", text, *text ? "\n" : "",
                                     (int)(len > base + 4 ? len - base - 4 : len), names[i] + (len > base + 4 ? base : 0),
                                     csv ? csv : "");
            free(text);
            text = more;
            free(csv);
            free(p);
        }
        os_free_list(names, n);
    } else if (k == DOC_TEXT) {
        char *profile = tool_printf("-env:UserInstallation=file://%s/cache/office", store_root());
        const char *args[] = {"soffice", profile, "--headless", "--cat", abs, NULL};
        pthread_mutex_lock(&g_mu);
        if (quiet_run(c, args, &text, err) && !strncmp(text, "\xEF\xBB\xBF", 3)) memmove(text, text + 3, strlen(text + 3) + 1);
        pthread_mutex_unlock(&g_mu);
        free(profile);
    }
    os_rmtree(dir);
    free(dir);
    return text;
}

// text without tags becomes paragraphs of HTML
static char *as_html(const char *content) {
    const char *p = content;
    while (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r') p++;
    if (*p == '<') return strdup(content);
    size_t cap = strlen(content) * 2 + 256, n = 0;
    char *out = malloc(cap);
    n += (size_t)sprintf(out, "<html><head><meta charset=\"utf-8\"></head><body><p>");
    for (const char *s = content; *s; s++) {
        const char *rep = *s == '<' ? "&lt;" : *s == '>' ? "&gt;" : *s == '&' ? "&amp;" : NULL;
        if (*s == '\n' && s[1] == '\n') { rep = "</p><p>"; s++; }
        else if (*s == '\n') rep = "<br>";
        const size_t m = rep ? strlen(rep) : 1;
        if (n + m + 32 > cap) out = realloc(out, cap *= 2);
        if (rep) memcpy(out + n, rep, m);
        else out[n] = *s;
        n += m;
    }
    memcpy(out + n, "</p></body></html>", 19);
    return out;
}

bool doc_make(const tool_ctx *c, const char *abs, const char *content, char **err) {
    const doc_kind k = doc_kind_of(abs);
    const char *e = ext_of(abs);
    if (k == DOC_SLIDES) { *err = tool_printf("error: presentations cannot be written; write a PDF or Word document"); return false; }
    char *dir = temp_dir();
    if (!dir) { *err = tool_printf("error: cannot make a temporary folder"); return false; }
    const bool sheet = k == DOC_SHEET;
    char *src = tool_printf("%s/document.%s", dir, sheet ? "csv" : "html");
    char *body = sheet ? strdup(content) : as_html(content);
    bool ok = os_write_file(src, body, strlen(body));
    free(body);
    const char *to = is(e, "pdf") ? "pdf:writer_pdf_Export" : is(e, "docx") ? "docx:MS Word 2007 XML"
                   : is(e, "doc") ? "doc:MS Word 97" : is(e, "odt") ? "odt" : is(e, "rtf") ? "rtf"
                   : is(e, "xlsx") ? "xlsx:Calc MS Excel 2007 XML" : is(e, "xls") ? "xls:MS Excel 97" : "ods";
    if (!ok) *err = tool_printf("error: cannot write a temporary file");
    else ok = office(c, sheet ? "CSV:44,34,76,1" : "HTML (StarWriter)", to, dir, src, err);
    if (ok) {
        char *made = tool_printf("%s/document.%s", dir, e);
        char *folder = strdup(abs);
        *strrchr(folder, '/') = 0;
        os_mkdirs(folder);
        free(folder);
        ok = os_copy(made, abs);
        if (!ok) *err = tool_printf("error: cannot write %s", abs);
        free(made);
    }
    os_rmtree(dir);
    free(dir);
    free(src);
    return ok;
}
