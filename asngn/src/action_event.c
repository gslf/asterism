/* Runtime observations for hosts; these events are never verification receipts. */
#include "asmodel_json.h"
#include "execution.h"
#include <stdlib.h>
#include <string.h>

void asngn_action_event(asngn_turn_state *t, const char *ref, const char *command, const char *args,
                        const astools_result *result, astools_err error, bool journaled) {
  asmodel_json_value *v = asmodel_json_object();
  uint8_t digest[32];
  char hash[65];
  const char *input = args ? args : "{}";
  core_sha256(input, strlen(input), digest);
  core_sha256_hex(digest, 32, hash);
  int bad = !v;
#define STRING(key, value) bad |= asmodel_json_object_set(v, key, asmodel_json_string(value))
#define BOOL(key, value) bad |= asmodel_json_object_set(v, key, asmodel_json_bool(value))
  bad |= asmodel_json_object_set(v, "schema", asmodel_json_int(1));
  STRING("action_id", t->action_id);
  STRING("turn_id", t->span_root);
  STRING("approval_id", t->approval_id);
  STRING("tool_ref", ref);
  STRING("command", command);
  STRING("arguments_sha256", hash);
  STRING("state", result ? "observed" : "dispatching");
  BOOL("journaled", journaled);
  if (result) {
    STRING("dispatch_error", astools_err_name(error));
    BOOL("tool_ok", error == ASTOOLS_OK && result->ok);
    /* The payload remains reopenable through the action journal, not telemetry. */
    const char *body = result->result_xcdn  ? result->result_xcdn
                       : result->error_code ? result->error_code
                                            : "unknown outcome";
    core_sha256(body, strlen(body), digest);
    core_sha256_hex(digest, 32, hash);
    STRING("observation_sha256", hash);
    bad |=
        asmodel_json_object_set(v, "observation_bytes", asmodel_json_int((long long)strlen(body)));
  }
#undef BOOL
#undef STRING
  char *text = bad ? NULL : asmodel_json_write(v, 0);
  asmodel_json_free(v);
  if (text)
    asngn_tele_emit(t->s->ctx, "action", t->span_root, NULL, t->s->slug, t->led.turn, text);
  free(text);
}

/* ── what the user sees of a call ─────────────────────────────────────── */

static void show_size(core_buf *b, size_t n) {
  if (n < 1000) (void)core_buf_printf(b, "(%zu bytes)", n);
  else (void)core_buf_printf(b, "(%.1f kB)", (double)n / 1000.0);
}

/* Short values are shown, long ones (file content) only by size. */
static void show_args(core_buf *b, const char *args) {
  asmodel_json_value *obj = NULL;
  if (!args || asmodel_json_parse(args, strlen(args), &obj) ||
      asmodel_json_typeof(obj) != ASMODEL_JSON_OBJECT) {
    asmodel_json_free(obj);
    return;
  }
  for (size_t i = 0; i < asmodel_json_object_count(obj) && i < 8; i++) {
    const char *key = asmodel_json_object_key_at(obj, i);
    const asmodel_json_value *v = asmodel_json_object_value_at(obj, i);
    const char *text = asmodel_json_string_value(v);
    char *json = text ? NULL : asmodel_json_write(v, 0);
    const char *shown = text ? text : json ? json : "";
    size_t n = strlen(shown);
    (void)core_buf_printf(b, " %s=", key);
    if (n > 80 || strchr(shown, '\n')) show_size(b, n);
    else (void)core_buf_appends(b, shown);
    free(json);
  }
  asmodel_json_free(obj);
}

static void show_emit(asngn_turn_state *t, asngn_stream_kind kind, core_buf *b) {
  char *masked = NULL;
  size_t n = 0;
  if (b->data && asngn_redact(b->data, b->len, &masked, &n) == ASNGN_OK)
    asngn_turn_stream_emit(t, kind, masked ? masked : b->data);
  free(masked);
  core_buf_free(b);
}

void asngn_tool_show(asngn_turn_state *t, const char *ref, const char *cmd, const char *args,
                     const char *suffix) {
  core_buf b;
  if (!t->stream_cb) return;
  core_buf_init(&b);
  (void)core_buf_printf(&b, "%s.%s", ref, cmd);
  show_args(&b, args);
  if (suffix) (void)core_buf_appends(&b, suffix);
  show_emit(t, ASNGN_STREAM_TOOL, &b);
}

void asngn_tool_show_result(asngn_turn_state *t, bool ok, const char *detail, long long ms) {
  core_buf b;
  if (!t->stream_cb) return;
  core_buf_init(&b);
  (void)core_buf_appends(&b, ok ? "ok" : "failed");
  if (ms >= 1000) (void)core_buf_printf(&b, " in %.1fs", (double)ms / 1000.0);
  if (detail && *detail) {
    size_t n = strlen(detail), shown = n > 160 ? 160 : n;
    while (shown && !core_utf8_valid(detail, shown)) shown--;
    (void)core_buf_appends(&b, ": ");
    for (size_t i = 0; i < shown; i++)
      (void)core_buf_appendc(&b, (unsigned char)detail[i] < 0x20 ? ' ' : detail[i]);
    if (shown < n) {
      (void)core_buf_appends(&b, "... ");
      show_size(&b, n);
    }
  }
  show_emit(t, ASNGN_STREAM_TOOL_RESULT, &b);
}
