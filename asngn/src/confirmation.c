/* Persist review data and decisions before allowing a mutating action. */
#include "approval.h"
#include "asmodel_json.h"
#include <stdlib.h>
#include <string.h>

static asngn_err publish(asngn_ctx *c, asngn_turn_state *t, const asngn_tool_note *note) {
  asngn_approval *a = NULL;
  asngn_err e = asngn_approval_get(t->s, &a);
  if (e != ASNGN_OK) return e;
  size_t n = strlen(a->arguments);
  if (n > 160) n = 160;
  while (n && !core_utf8_valid(a->arguments, n))
    n--;
  char *snippet = core_strndup(a->arguments, n);
  asmodel_json_value *v = snippet ? asmodel_json_string(snippet) : NULL;
  char *quoted = asmodel_json_write(v, 0);
  asmodel_json_free(v);
  free(snippet);
  core_buf b;
  core_buf_init(&b);
  e = quoted
          ? asngn_buf_printf(&b,
                             "{confirm_id:u\"%s\",tool:\"%s\",command:\"%s\",args:%s,"
                             "arguments_sha256:\"%s\",package_sha256:\"%s\",snapshot:\"%s\","
                             "destructive:%s,read_only:%s,network:%s,taint:\"%s\"}",
                             a->id, a->tool_ref, a->command, quoted, a->arguments_sha256,
                             a->package_sha256, a->snapshot, note->destructive ? "true" : "false",
                             note->read_only ? "true" : "false",
                             note->network ? "true" : "false", asngn_origin_name(t->taint))
          : ASNGN_ERR_NOMEM;
  if (e == ASNGN_OK)
    asngn_tele_emit(c, "confirm", t->span_root, NULL, t->s->slug, t->led.turn, b.data);
  core_buf_free(&b);
  free(quoted);
  asngn_approval_free(a);
  return e;
}

static bool routine_action(const astools_selected_command *tool, const char *args,
                           const asngn_tool_note *note) {
  if (note->network || note->delegate) return false;
  if (note->read_only && !note->destructive) return true;
  if (!strcmp(tool->tool, "fs.mkdir")) return true;
  if (strcmp(tool->tool, "fs.write")) return false;
  /* The standard fs package uses exclusive creation, including when mode
   * is omitted. Checking whether the destination exists would race a writer. */
  xcdn_document_t *doc = xcdn_parse(args, NULL);
  const xcdn_value_t *obj = doc && doc->values_len == 1 ? doc->values[0]->value : NULL;
  const xcdn_value_t *mode = obj ? asngn_xfield(obj, "mode") : NULL;
  bool create = obj && obj->type == XCDN_VAL_OBJECT &&
                (!mode || (asngn_xstr(mode) && !strcmp(asngn_xstr(mode), "create")));
  xcdn_document_free(doc);
  return create;
}

asngn_err asngn_call_confirm(asngn_ctx *c, asngn_turn_state *t,
                             const astools_selected_command *tool, const char *args,
                             const asngn_tool_note *note, bool *allowed, const char **deny_code) {
  asngn_session *s = t->s;
  char grant[65], id[37], snapshot[65];
  *allowed = false;
  *deny_code = "astools/denied";
  t->approval_id[0] = 0;
  /* Lanes share the host policy. Only the local interactive host opts into
   * session permissions. Other origins retain their host's taint gate. */
  asngn_ctx *host = c->owner ? c->owner : c;
  asngn_confirm_mode policy = host->cfg.autoconfirm;
  bool interactive = host->session_permissions && t->opts.origin == ASNGN_ORIGIN_HOST;
  bool tainted = t->taint != ASNGN_ORIGIN_HOST && t->taint != ASNGN_ORIGIN_OWNER;
  bool gated = tainted && (!note->read_only || note->destructive || note->network);
  if (interactive) {
    asngn_permission level = asngn_session_permission(s);
    if (level == ASNGN_PERMISSION_ALLOW ||
        (level == ASNGN_PERMISSION_AUTO && !gated && routine_action(tool, args, note))) {
      *allowed = true;
      return ASNGN_OK;
    }
  } else if (gated) {
    if (policy != ASNGN_CONFIRM_PROMPT) {
      *deny_code = "asngn/tainted-confirm-required";
      return ASNGN_OK;
    }
  } else {
    if ((note->read_only && !note->destructive) || policy == ASNGN_CONFIRM_ALLOW ||
        (policy == ASNGN_CONFIRM_PROMPT &&
         t->security_profile == ASNGN_SECURITY_AUTOMATION_CI && !note->destructive)) {
      *allowed = true;
      return ASNGN_OK;
    }
    if (policy == ASNGN_CONFIRM_DENY) {
      *deny_code = "asngn/confirm-required";
      return ASNGN_OK;
    }
  }
  asngn_approval_grant_key(t, tool, grant);
  for (size_t i = 0; !interactive && !gated && i < s->allow_n; i++)
    if (!strcmp(s->allow[i], grant)) {
      *allowed = true;
      return ASNGN_OK;
    }

  asngn_err e = asngn_approval_prepare(t, tool, args, id, snapshot);
  if (e != ASNGN_OK) return e;
  os_mutex_lock(&c->confirm.mu);
  snprintf(c->confirm.id, sizeof c->confirm.id, "%s", id);
  c->confirm.decided = c->confirm.allow = c->confirm.session_wide = 0;
  c->confirm.session = s;
  os_mutex_unlock(&c->confirm.mu);
  e = publish(c, t, note);
  os_mutex_lock(&c->confirm.mu);
  while (e == ASNGN_OK && !c->confirm.decided && !t->cancel && !asngn_turn_expired(c, t)) {
    os_rwlock_rdlock(&s->lock);
    bool broken = s->recovery_required;
    os_rwlock_rdunlock(&s->lock);
    if (broken) {
      e = ASNGN_ERR_IO;
      break;
    }
#ifdef ASTERISM_NO_THREADS
    /* The caller cannot answer later while submit owns its only thread. */
    e = asngn_seterr(c, ASNGN_ERR_DENIED,
                    "synchronous confirmation requires a decision in the confirm event callback");
    break;
#else
    os_cond_timedwait(&c->confirm.cv, &c->confirm.mu, 100);
#endif
  }
  bool decided = c->confirm.decided != 0, allow = c->confirm.allow != 0;
  int wide = c->confirm.session_wide;
  c->confirm.id[0] = 0;
  c->confirm.decided = 0;
  c->confirm.session = NULL;
  os_mutex_unlock(&c->confirm.mu);

  asngn_approval_status status = ASNGN_APPROVAL_INTERRUPTED;
  if (e == ASNGN_OK && decided && !t->cancel && !asngn_turn_expired(c, t)) {
    if (!allow) return ASNGN_OK; /* The denial is already durable. */
    char current[65];
    e = asngn_approval_snapshot(s, current);
    if (e == ASNGN_OK && !strcmp(snapshot, current) &&
        astools_selection_validate(t->tool_selection, tool->tool, args) == ASTOOLS_OK)
      status = ASNGN_APPROVAL_CONSUMED;
    else {
      status = ASNGN_APPROVAL_INVALIDATED;
      *deny_code = "asngn/approval-stale";
    }
  } else {
    *deny_code = t->cancel ? "astools/cancelled" : "asngn/confirm-timeout";
  }
  os_rwlock_wrlock(&s->lock);
  asngn_approval *a = s->approvals->current;
  asngn_err saved = ASNGN_OK;
  if (a->status == ASNGN_APPROVAL_PENDING || a->status == ASNGN_APPROVAL_APPROVED)
    saved = asngn_approval_transition(s, status, a->session_wide);
  os_rwlock_wrunlock(&s->lock);
  if (e != ASNGN_OK) return e;
  if (saved != ASNGN_OK) return saved;
  *allowed = status == ASNGN_APPROVAL_CONSUMED;
  if (*allowed) memcpy(t->approval_id, id, 37);
  /* A tainted review is one-shot: it never becomes a standing grant. */
  if (*allowed && wide && !interactive && !gated) {
    char **next = realloc(s->allow, (s->allow_n + 1) * sizeof *next);
    if (next) {
      s->allow = next;
      s->allow[s->allow_n] = core_strdup(grant);
      if (s->allow[s->allow_n]) s->allow_n++;
    }
  }
  return ASNGN_OK;
}
