/* Forgetting: a scope's source memory and what was derived from it. */
#include "source_internal.h"
#include "source_deferred.h"
#include "store_files.h"
#include <stdlib.h>
#include <string.h>

typedef struct { char (*v)[72]; size_t n, cap; } ref_set;

static asper_err ref_add(ref_set *s, const char *ref) {
  if (!ref[0]) return ASPER_OK;
  if (s->n == s->cap) {
    size_t cap = s->cap ? s->cap * 2 : 64;
    char (*grown)[72] = realloc(s->v, cap * sizeof *grown);
    if (!grown) return ASPER_ERR_NOMEM;
    s->v = grown; s->cap = cap;
  }
  snprintf(s->v[s->n++], 72, "%s", ref);
  return ASPER_OK;
}
static int ref_cmp(const void *a, const void *b) { return strcmp(a, b); }

/* Every object a scope's events refer to. */
static asper_err scope_refs(asper_ctx *c, const char *scope, ref_set *out) {
  unsigned long long cursor = 0, next = 0;
  asper_err e = ASPER_OK;
  for (;;) {
    asper_event *events = NULL; size_t n = 0;
    e = asper_event_search(c, scope, "", cursor, 1000, &events, &n, &next);
    for (size_t i = 0; e == ASPER_OK && i < n; i++) e = ref_add(out, events[i].object_ref);
    asper_events_free(events, n);
    if (e != ASPER_OK || n == 0 || next == cursor) return e;
    cursor = next;
  }
}

/* The registered scopes, one per line; rewritten without `drop` when given. */
static asper_err scope_index(asper_ctx *c, const char *drop, char **out, size_t *bytes) {
  char *dir = asper_source_dir(c, "scopes"), *path, *text = NULL;
  size_t len = 0, kept = 0;
  asper_err e;
  *out = NULL; *bytes = 0;
  if (!dir) return ASPER_ERR_IO;
  path = os_path_join(dir, "index.log"); free(dir);
  if (!path) return ASPER_ERR_NOMEM;
  os_mutex_lock(&c->source_mu);
  e = asper_source_text_read(path, ASPER_SCOPE_INDEX_BYTES, &text, &len);
  if (e == ASPER_ERR_NOT_FOUND) e = ASPER_OK;
  if (e == ASPER_OK && drop && text) {
    for (size_t at = 0; at < len;) {
      char *nl = memchr(text + at, '\n', len - at);
      size_t n = nl ? (size_t)(nl - text - at) + 1 : len - at;
      if (!(n == strlen(drop) + 1 && !memcmp(text + at, drop, n - 1))) {
        memmove(text + kept, text + at, n); kept += n;
      }
      at += n;
    }
    if (kept != len) e = asper_store_file_write(c, path, text, kept, false);
    len = kept; text[len] = 0;
  }
  os_mutex_unlock(&c->source_mu);
  free(path);
  if (e != ASPER_OK) { free(text); return e; }
  *out = text; *bytes = len; return ASPER_OK;
}

asper_err asper_objects_release(asper_ctx *c, const char *const *refs, size_t n) {
  ref_set used = {0};
  char *index = NULL; size_t bytes = 0;
  if (!c || (!refs && n)) return ASPER_ERR_INVALID;
  for (size_t i = 0; i < n; i++)
    if (!asper_source_object_valid(refs[i])) return asper_seterr(c, ASPER_ERR_INVALID, "source: invalid object reference");
  if (!n) return ASPER_OK;
  asper_err e = scope_index(c, NULL, &index, &bytes);
  for (size_t at = 0; e == ASPER_OK && at < bytes;) {
    char *nl = memchr(index + at, '\n', bytes - at), scope[65];
    size_t len = nl ? (size_t)(nl - index - at) : bytes - at;
    if (len && len < sizeof scope) {
      memcpy(scope, index + at, len); scope[len] = 0;
      if (asper_source_scope_valid(scope)) e = scope_refs(c, scope, &used);
    }
    at += len + 1;
  }
  if (e == ASPER_OK && used.n) qsort(used.v, used.n, sizeof *used.v, ref_cmp);
  os_mutex_lock(&c->source_mu);
  for (size_t i = 0; e == ASPER_OK && i < n; i++) {
    char key[72], *path;
    snprintf(key, sizeof key, "%s", refs[i]);
    if (used.n && bsearch(key, used.v, used.n, sizeof *used.v, ref_cmp)) continue;
    path = asper_source_object_path(c, refs[i]);
    if (!path) { e = ASPER_ERR_NOMEM; break; }
    e = os_remove_file(path); free(path);
    if (e == ASPER_ERR_NOT_FOUND) e = ASPER_OK;
  }
  os_mutex_unlock(&c->source_mu);
  free(used.v); free(index);
  return e == ASPER_OK ? e : asper_seterr(c, e, "source: cannot release objects");
}

/* Retire the records that match; the store purges retired records itself. */
static asper_err retire(asper_ctx *c, const char *provenance, const char *project,
                        const char *reason) {
  asper_record **recs = NULL; size_t n = 0, plen = provenance ? strlen(provenance) : 0;
  asper_err e = asper_memory_list(c, project ? ASPER_SECTION_PROJECT : ASPER_SECTION_ANY,
                                  project, 0, &recs, &n);
  for (size_t i = 0; e == ASPER_OK && i < n; i++) {
    const asper_evidence *ev = asper_record_evidence(recs[i]);
    if (provenance && (asper_record_locked(recs[i]) || !ev ||
                       strncmp(ev->provenance, provenance, plen)))
      continue;
    e = asper_memory_deprecate(c, asper_record_id(recs[i]), reason);
  }
  asper_records_free(recs, n);
  return e;
}

asper_err asper_scope_forget(asper_ctx *c, const char *scope) {
  ref_set refs = {0};
  char *index = NULL, *dir = NULL, **names = NULL, provenance[96];
  size_t bytes = 0, names_n = 0;
  if (!c || !asper_source_scope_valid(scope)) return c ? asper_seterr(c, ASPER_ERR_INVALID, "source: invalid scope") : ASPER_ERR_INVALID;
  for (size_t i = 0; i < c->source_deferred_n; i++)
    if (!strcmp(c->source_deferrals[i].scope, scope))
      return asper_seterr(c, ASPER_ERR_BUSY, "source: scope %s has events in %s; remove them first",
                          scope, ASPER_DEFERRED_FILE);
  /* No curation runs, and none starts, while its input is taken away. */
  asper_cycle_slot_acquire(c);
  asper_source_pending_drop(c, scope);
  asper_turn_queue_drop_scope(c, scope);
  asper_err e = scope_refs(c, scope, &refs);
  if (e == ASPER_OK) {
    dir = asper_source_scope_path(c, scope, "");
    if (!dir) e = ASPER_ERR_NOMEM;
  }
  if (e == ASPER_OK) {
    size_t len = strlen(dir);
    while (len > 1 && (dir[len - 1] == '/' || dir[len - 1] == '\\')) dir[--len] = 0;
    os_mutex_lock(&c->source_mu);
    e = os_list_dir(dir, &names, &names_n);
    for (size_t i = 0; i < names_n; i++) {
      char *path = e == ASPER_OK ? os_path_join(dir, names[i]) : NULL;
      if (e == ASPER_OK && !path) e = ASPER_ERR_NOMEM;
      if (e == ASPER_OK) e = os_remove_file(path);
      if (e == ASPER_ERR_NOT_FOUND) e = ASPER_OK;
      free(path); free(names[i]);
    }
    free(names);
    if (e == ASPER_OK) e = os_remove_dir(dir);
    if (e == ASPER_ERR_NOT_FOUND) e = ASPER_OK;
    os_mutex_unlock(&c->source_mu);
  }
  if (e == ASPER_OK) e = scope_index(c, scope, &index, &bytes);
  free(index); free(dir);
  if (e == ASPER_OK && refs.n) {
    const char **list = malloc(refs.n * sizeof *list);
    if (!list) e = ASPER_ERR_NOMEM;
    for (size_t i = 0; list && i < refs.n; i++) list[i] = refs.v[i];
    if (list) e = asper_objects_release(c, list, refs.n);
    free(list);
  }
  free(refs.v);
  asper_cycle_slot_release(c);
  if (e != ASPER_OK) return asper_seterr(c, e, "source: cannot forget scope %s", scope);
  snprintf(provenance, sizeof provenance, "curator:scope:%s;", scope);
  return retire(c, provenance, NULL, "its session was deleted");
}

asper_err asper_project_forget(asper_ctx *c, const char *slug) {
  if (!c || !slug || !slug[0]) return ASPER_ERR_INVALID;
  return retire(c, NULL, slug, "its project was removed");
}
