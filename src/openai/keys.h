#ifndef ASTERISM_OPENAI_KEYS_H
#define ASTERISM_OPENAI_KEYS_H

#include "../json.h"

// The API controller serializes these operations with its settings lock.
// A failed save must leave the previous list and authentication policy intact.
bool api_keys_managed(void);
bool api_keys_match(const char *value, const char *cli_key);
bool api_keys_load(const jval *list);
void api_keys_lock_out(void);
void api_keys_write(jw *w, bool disk);
const char *api_keys_change(const jval *create, const jval *revoke, char secret[72], bool (*save)(void));

#endif
