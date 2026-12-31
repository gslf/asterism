#ifndef ASTERISM_CATALOG_H
#define ASTERISM_CATALOG_H

#include "json.h"

#define INTERNAL_ENGINE "asterism-inferenz"

// Initialized before starting worker threads. Entries and their strings live until exit.
const jval *catalog(void);
const jval *catalog_find(const char *engine, const char *id);
bool catalog_dir(char *dir, size_t cap, const char *engine, const jval *entry);
const char *catalog_default_file(void);
const char *catalog_worker(const char *id);
bool catalog_path(char *path, size_t cap, const char *dir, const jval *entry, const jval *file);
void catalog_list(jw *w, const char *filter);

#endif
