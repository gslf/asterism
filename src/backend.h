#ifndef ASTERISM_BACKEND_H
#define ASTERISM_BACKEND_H
#include "catalog.h"
int backend_helper(const char *action, const char *engine, const char *id, char *port, bool cuda, const char *data_dir);
bool backend_modelfile(const jval *entry, const char *dir, char *file, size_t cap, const char *data_dir);
#endif
