// Private storage helpers. The caller holds store_mutex for each read-modify-write.
#ifndef ASTERISM_STORE_INTERNAL_H
#define ASTERISM_STORE_INTERNAL_H

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../store.h"
#include "../os.h"

extern pthread_mutex_t store_mutex;
void store_path_of(char *out, size_t n, const char *a, const char *b, const char *c);
bool store_id_ok(const char *id);
jval *store_read_json(const char *path);
void store_copy(char *dst, size_t n, const jval *o, const char *key, const char *def);
bool store_session_load(const char *path, session_info *s);
bool store_session_put_locked(session_info *s, bool create);
bool project_available_locked(const char *id);

#endif
