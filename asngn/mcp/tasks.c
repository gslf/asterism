/* Bounded event retention. Cursor gaps are explicit; polling never waits for
 * an entire turn, and only the main thread writes JSON-RPC responses. */
#include "tasks.h"
#include "work.h"
#include "os.h"
#include <stdlib.h>
#include <string.h>
#define EVENTS 256
#define EVENT_BYTES 4096

struct mcp_job {
  asngn_task *task;
  asngn_session *session;
  asngn_turn_result result;
  asngn_err outcome;
  int done;
  os_mutex mu;
  unsigned long long next;
  struct { char *text; asngn_stream_kind kind; int truncated; } events[EVENTS];
  /* Pieces of live text arrive one token at a time. They are joined here
   * and become one event when the kind changes, the buffer fills, or the
   * client polls, so they cannot push the other events out of the ring. */
  char pieces[EVENT_BYTES + 1];
  size_t pieces_n;
  asngn_stream_kind pieces_kind;
};

static int is_piece(asngn_stream_kind kind) {
  return kind == ASNGN_STREAM_THINKING || kind == ASNGN_STREAM_DRAFT ||
         kind == ASNGN_STREAM_TOOL_INPUT;
}

/* j->mu held. */
static void store(mcp_job *j, asngn_stream_kind kind, const char *source, size_t n, int truncated) {
  char *text = malloc(n + 1);
  if (text) { memcpy(text, source, n); text[n] = 0; }
  size_t slot = (size_t)(j->next++ % EVENTS);
  free(j->events[slot].text);
  j->events[slot].text = text;
  j->events[slot].kind = kind;
  j->events[slot].truncated = truncated || !text;
}

static void flush_pieces(mcp_job *j) {
  if (j->pieces_n) store(j, j->pieces_kind, j->pieces, j->pieces_n, 0);
  j->pieces_n = 0;
}

static void event(const asngn_stream_event *ev, void *ud) {
  mcp_job *j = ud;
  size_t n = strlen(ev->text), original = n;
  if (n > EVENT_BYTES) {
    n = EVENT_BYTES;
    while (n && ((unsigned char)ev->text[n] & 0xc0) == 0x80) n--;
  }
  os_mutex_lock(&j->mu);
  if (is_piece(ev->kind)) {
    if (j->pieces_n && (j->pieces_kind != ev->kind || j->pieces_n + n > EVENT_BYTES)) flush_pieces(j);
    memcpy(j->pieces + j->pieces_n, ev->text, n);
    j->pieces_n += n;
    j->pieces_kind = ev->kind;
  } else {
    flush_pieces(j);
    store(j, ev->kind, ev->text, n, original != n);
  }
  os_mutex_unlock(&j->mu);
}

asngn_err mcp_job_submit(asngn_session *session, const char *message, mcp_job **out) {
  mcp_job *j = calloc(1, sizeof *j);
  asngn_err e;
  *out = NULL;
  if (!j) return ASNGN_ERR_NOMEM;
  j->session = session;
  os_mutex_init(&j->mu);
  e = asngn_submit_stream(session, message, NULL, event, j, &j->task);
  if (e != ASNGN_OK) { os_mutex_destroy(&j->mu); free(j); return e; }
  *out = j;
  return ASNGN_OK;
}
const char *mcp_job_id(const mcp_job *j) { return asngn_task_id(j->task); }
asngn_err mcp_job_cancel(mcp_job *j) { return asngn_task_cancel(j->task); }

asngn_err mcp_job_poll(mcp_job *j, unsigned long long cursor, asmodel_json_value **out) {
  asmodel_json_value *o = asmodel_json_object(), *events = asmodel_json_array();
  int ok = o && events;
  *out = NULL;
  if (!j->done) {
    j->outcome = asngn_task_wait(j->task, 1, &j->result);
    j->done = j->outcome != ASNGN_ERR_BUSY;
  }
  os_mutex_lock(&j->mu);
  flush_pieces(j);
  unsigned long long first = j->next > EVENTS ? j->next - EVENTS : 0;
  if (cursor > j->next) { os_mutex_unlock(&j->mu); asmodel_json_free(o); asmodel_json_free(events); return ASNGN_ERR_INVALID; }
  ok &= asmodel_json_object_set(o, "cursor_gap", asmodel_json_bool(cursor < first)) == 0;
  if (cursor < first) cursor = first;
  for (; ok && cursor < j->next; cursor++) {
    size_t i = (size_t)(cursor % EVENTS);
    asmodel_json_value *v = asmodel_json_object();
    ok = v != NULL;
    ok &= asmodel_json_object_set(v, "cursor", asmodel_json_int((long long)cursor)) == 0;
    ok &= asmodel_json_object_set(v, "kind", asmodel_json_int(j->events[i].kind)) == 0;
    ok &= asmodel_json_object_set(v, "text", asmodel_json_string(j->events[i].text ? j->events[i].text : "")) == 0;
    ok &= asmodel_json_object_set(v, "truncated", asmodel_json_bool(j->events[i].truncated)) == 0;
    ok &= asmodel_json_array_push(events, v) == 0;
  }
  ok &= asmodel_json_object_set(o, "next_cursor", asmodel_json_int((long long)j->next)) == 0;
  os_mutex_unlock(&j->mu);
  ok &= asmodel_json_object_set(o, "events", events) == 0;
  ok &= asmodel_json_object_set(o, "done", asmodel_json_bool(j->done)) == 0;
  ok &= asmodel_json_object_set(o, "task_id", asmodel_json_string(mcp_job_id(j))) == 0;
  if (j->done) {
    ok &= asmodel_json_object_set(o, "outcome", asmodel_json_string(asngn_err_name(j->outcome))) == 0;
    ok &= asmodel_json_object_set(o, "answer", asmodel_json_string(j->result.answer ? j->result.answer : "")) == 0;
    ok &= mcp_work_status(j->session,asngn_task_work_revision(j->task),o) == ASNGN_OK;
  }
  if (!ok) { asmodel_json_free(o); return ASNGN_ERR_NOMEM; }
  *out = o;
  return ASNGN_OK;
}

void mcp_job_free(mcp_job *j) {
  if (!j) return;
  if (!j->done) (void)asngn_task_cancel(j->task);
  asngn_task_free(j->task); /* joins before callback storage is released */
  asngn_turn_result_free(&j->result);
  for (size_t i = 0; i < EVENTS; i++) free(j->events[i].text);
  os_mutex_destroy(&j->mu);
  free(j);
}

int mcp_job_uses_session(const mcp_job *job, const asngn_session *session) {
  return job && job->session == session;
}
