#include "catalog.h"
#include "model.h"
#include "util.h"
#include <string.h>

static const char source[] = {
#embed "../models.json"
    , 0};

static bool ends(const char *s, const char *suffix) {
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && !strcmp(s + n - m, suffix);
}

static bool valid_entry(const char *engine, const jval *m) {
    const char *safe = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.";
    if (!*m->key || strlen(m->key) >= 64 || m->key[0] == '.' || m->key[0] == '-' ||
        strspn(m->key, safe) != strlen(m->key)) return false;
    const char *format = json_str(json_get(m, "format"), "");
    const jval *files = json_get(m, "files");
    const char *rev = json_str(json_get(m, "revision"), "");
    if (json_int(json_get(m, "ram_gib"), 0) <= 0 || json_int(json_get(m, "vram_gib"), -1) < 0 ||
        json_num(json_get(m, "active_billion"), 0) <= 0 || !files || files->type != JOBJ || !files->child || !*json_str(json_get(m, "repo"), "") ||
        strlen(rev) != 40 || strspn(rev, "0123456789abcdef") != 40) return false;
    bool native = !strcmp(engine, INTERNAL_ENGINE);
    bool nano = native && !strcmp(m->key, NANO_ID);
    if (native && catalog_worker(m->key)) {
        const char *hash = json_str(json_get(m, "sha256"), "");
        if (strlen(hash) != 64 || strspn(hash, "0123456789abcdef") != 64) return false;
        if (files->len != 2 || strcmp(files->child->next->key, nano ? "LICENSE.md" : "LICENSE")) return false;
        if (strcmp(files->child->key, nano ? NANO_ID "-mxfp4-q8.gguf" : Q4_ARCH "-q4q8.asterism.gguf")) return false;
    }
    bool tensors = false;
    for (const jval *f = files->child; f; f = f->next) {
        if (!*f->key || strlen(f->key) > 200 || strspn(f->key, safe) != strlen(f->key) || f->key[0] == '.' || json_int(f, 0) <= 0) return false;
        if (ends(f->key, ".safetensors")) tensors = true;
        if (native && !catalog_worker(m->key) && !ends(f->key, ".asterism.gguf")) return false;
    }
    if (native) return !strcmp(format, nano ? "gguf" : "asterism-gguf");
    if (!strcmp(engine, "vllm")) return json_int(json_get(m, "cpu_ram_gib"), 0) > 0 && !strcmp(format, "safetensors") && tensors && json_get(files, "config.json");
    return !strcmp(engine, "ollama") && !strcmp(format, "gguf") && files->len == 1 &&
           ends(files->child->key, ".gguf") && !ends(files->child->key, ".asterism.gguf");
}

const jval *catalog(void) {
    static jval *root;
    if (!root) {
        char err[128];
        root = json_parse(source, sizeof(source)-1, err, sizeof(err));
        if (!root || !json_get(root, INTERNAL_ENGINE)) asterism_die("invalid models.json");
        for (const jval *e = root->child; e; e = e->next) {
            if (e->type != JOBJ || !e->child) asterism_die("invalid engine in models.json");
            for (const jval *m = e->child; m; m = m->next)
                if (!valid_entry(e->key, m)) asterism_die("invalid models.json entry %s/%s", e->key, m->key);
        }
    }
    return root;
}

const jval *catalog_find(const char *engine, const char *id) {
    const jval *e = json_get(catalog(), engine);
    return id ? json_get(e, id) : e ? e->child : NULL;
}

bool catalog_dir(char *dir, size_t cap, const char *engine, const jval *entry) {
    int n = !strcmp(engine, INTERNAL_ENGINE) ? snprintf(dir, cap, "%s/models", asterism_model_root()) :
        snprintf(dir, cap, "%s/models/%s/%s", asterism_model_root(), engine, entry->key);
    return n >= 0 && (size_t)n < cap;
}

const char *catalog_worker(const char *id) {
    if (id && !strcmp(id, Q4_ARCH)) return "asterism-qwen4";
    if (id && !strcmp(id, NANO_ID)) return "asterism-nano";
    return NULL;
}

bool catalog_path(char *path, size_t cap, const char *dir, const jval *entry, const jval *file) {
    // Match the converters' sidecar names in the shared native models folder.
    int n;
    if (catalog_worker(entry->key) && !strncmp(file->key, "LICENSE", 7)) {
        const char *gguf = json_get(entry, "files")->child->key;
        n = snprintf(path, cap, "%s/%.*s.%s", dir, (int)strlen(gguf) - 5, gguf, file->key);
    } else n = snprintf(path, cap, "%s/%s", dir, file->key);
    return n >= 0 && (size_t)n < cap;
}

const char *catalog_default_file(void) {
    return json_get(catalog_find(INTERNAL_ENGINE, NULL), "files")->child->key;
}
