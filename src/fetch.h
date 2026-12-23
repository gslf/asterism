#ifndef ASTERISM_FETCH_H
#define ASTERISM_FETCH_H

#include "catalog.h"

// Download a catalog entry, checking all files and resuming partial downloads.
bool asterism_fetch_model(const jval *model, const char *dir, char *err, size_t errlen);
void fetch_progress(jw *w);
int64_t disk_free(const char *dir);
int run_program(char *const argv[]);

#endif
