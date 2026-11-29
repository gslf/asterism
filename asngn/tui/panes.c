/*
 * panes.c — the three views of the inspector of the ⁂ asngn TUI and the
 * telemetry ingest that feeds them.
 *
 * Each #asngn_event xCDN line is parsed with xcdn on the main thread (the
 * engine callback only queued the text) and folded into a handful of app
 * counters. Tool calls and warnings also go into a rolling ring of 256
 * rows, which the monitor view lists. Unknown kinds are ignored.
 *
 * MIT License — per aspera ad astra.
 */

#include "tui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "xcdn.h"

/* ── xcdn field helpers ───────────────────────────────────────────────── */

static const xcdn_value_t *field(const xcdn_value_t *obj, const char *k) {
  xcdn_node_t *n;
  if (obj == NULL || obj->type != XCDN_VAL_OBJECT) return NULL;
  n = xcdn_object_get(obj, k);
  return n != NULL ? n->value : NULL;
}

static const char *js(const xcdn_value_t *obj, const char *k,
                      const char *dflt) {
  const xcdn_value_t *v = field(obj, k);
  const char *s = v != NULL ? xcdn_value_as_string(v) : NULL;
  return s != NULL ? s : dflt;
}

static long long ji(const xcdn_value_t *obj, const char *k,
                    long long dflt) {
  const xcdn_value_t *v = field(obj, k);
  if (v == NULL) return dflt;
  if (v->type == XCDN_VAL_INT) return (long long)xcdn_value_as_int(v);
  if (v->type == XCDN_VAL_FLOAT) return (long long)xcdn_value_as_float(v);
  return dflt;
}

static double jf(const xcdn_value_t *obj, const char *k, double dflt) {
  const xcdn_value_t *v = field(obj, k);
  if (v == NULL) return dflt;
  if (v->type == XCDN_VAL_FLOAT) return xcdn_value_as_float(v);
  if (v->type == XCDN_VAL_INT) return (double)xcdn_value_as_int(v);
  return dflt;
}

static int jb(const xcdn_value_t *obj, const char *k, int dflt) {
  const xcdn_value_t *v = field(obj, k);
  if (v == NULL || v->type != XCDN_VAL_BOOL) return dflt;
  return xcdn_value_as_bool(v) ? 1 : 0;
}

/* ── event ring ───────────────────────────────────────────────────────── */

static tui_ev *ev_push(tui_evring *r) {
  tui_ev *e = &r->ev[r->seq % TUI_EV_CAP];
  memset(e, 0, sizeof *e);
  e->ok = -1;
  r->seq++;
  return e;
}

static const tui_ev *ev_at(const tui_evring *r, uint64_t seq) {
  if (seq >= r->seq || r->seq - seq > TUI_EV_CAP) return NULL;
  return &r->ev[seq % TUI_EV_CAP];
}

static void spark_push(tui_app *a, int v) {
  if (a->spark_n == TUI_SPARK_N) {
    memmove(a->spark, a->spark + 1,
            (TUI_SPARK_N - 1) * sizeof a->spark[0]);
    a->spark_n--;
  }
  a->spark[a->spark_n++] = v;
}

/* ── ingest ───────────────────────────────────────────────────────────── */

void tui_events_ingest(tui_app *a, const char *line_xcdn) {
  xcdn_error_t err;
  xcdn_document_t *doc;
  const xcdn_node_t *node;
  const xcdn_value_t *obj = NULL, *data;
  const char *kind;

  doc = xcdn_parse(line_xcdn, &err);
  if (doc == NULL) {
    /* a dropped event can be one the engine is blocked on (confirm),
     * so a malformed line gets a visible row instead of silence */
    tui_ev *e = ev_push(&a->evs);
    snprintf(e->name, sizeof e->name, "bad event: %.24s", xcdn_error_kind_str(err.kind));
    e->red = 1;
    a->dirty = a->structural = 1;
    return;
  }
  node = xcdn_document_get(doc, 0);
  if (node != NULL && node->value != NULL &&
      node->value->type == XCDN_VAL_OBJECT)
    obj = node->value;
  kind = js(obj, "kind", NULL);
  data = field(obj, "data");
  if (kind == NULL) {
    xcdn_document_free(doc);
    return;
  }
  a->dirty = a->structural = 1;

  if (strcmp(kind, "turn_start") == 0) {
    a->turn_tokens = 0;
    a->turn_guard_stop = 0;
  } else if (strcmp(kind, "model_call") == 0) {
    long long toks = ji(data, "tokens_in", 0) + ji(data, "tokens_out", 0);
    const char *task = js(data, "task", "call");
    double tps = jf(data, "tps", -1.0);
    if (strcmp(task, "answer") == 0) {
      if (tps > 0.0) a->tps_last = tps; /* status-line speed */
    } else {
      a->aux_tokens += toks;
    }
    a->turn_tokens += toks;
    a->now_what[0] = '\0'; /* phase done */
  } else if (strcmp(kind, "tool_call") == 0) {
    tui_ev *e = ev_push(&a->evs);
    snprintf(e->name, sizeof e->name, "%.16s.%.16s", js(data, "tool", "tool"),
             js(data, "command", "?"));
    if (jb(data, "cached", 0)) {
      snprintf(e->extra, sizeof e->extra, "reused");
      e->ok = 1;
    } else {
      tui_fmt_ms(e->extra, sizeof e->extra, ji(data, "ms", 0));
      e->ok = jb(data, "ok", 0);
    }
    e->red = !e->ok;
    a->now_what[0] = '\0'; /* phase done */
  } else if (strcmp(kind, "guard") == 0) {
    const char *g = js(data, "guard", "?");
    if (strcmp(g, "step_budget") == 0 || strcmp(g, "tool_cap") == 0 ||
        strcmp(g, "oscillation") == 0)
      a->turn_guard_stop = 1;
  } else if (strcmp(kind, "confirm") == 0) {
    tui_confirm_open(a, js(data, "confirm_id", ""), jb(data, "destructive", 0));
  } else if (strcmp(kind, "phase") == 0) {
    /* the live "now" marker of the bottom line */
    const char *what = js(data, "what", "");
    if (strcmp(what, "generate") == 0)
      snprintf(a->now_what, sizeof a->now_what, "%.16s @ %.16s",
               js(data, "task", "?"), js(data, "model", "?"));
    else if (strcmp(what, "load") == 0)
      snprintf(a->now_what, sizeof a->now_what, "load %.16s",
               js(data, "model", "?"));
    else if (strcmp(what, "tool") == 0)
      snprintf(a->now_what, sizeof a->now_what, "%.16s.%.16s",
               js(data, "tool", "?"), js(data, "command", "?"));
    else
      a->now_what[0] = '\0'; /* "idle" and anything unknown */
    a->now_t0_ms = tui_now_ms();
  } else if (strcmp(kind, "turn_end") == 0) {
    a->now_what[0] = '\0';
    if (a->turn_tokens > 0)
      spark_push(a, (int)(a->turn_tokens > 1000000 ? 1000000
                                                   : a->turn_tokens));
  } else if (strcmp(kind, "error") == 0) {
    tui_ev *e = ev_push(&a->evs);
    snprintf(e->name, sizeof e->name, "error %.31s", js(data, "code", ""));
    e->red = 1;
    a->now_what[0] = '\0';
  }

  xcdn_document_free(doc);
}

/* asngn_log hands the callback the full formatted record
 * ("<RFC3339> LEVEL SUBSYS  message"). Only the message fits a row: the
 * head is dropped, and the row color says WARN or ERROR. Tolerates a bare
 * message with no head. */
static const char *log_message(const char *msg) {
  const char *p = msg;
  int i;
  for (i = 0; i < 4; i++)
    if (p[i] < '0' || p[i] > '9') return msg; /* no timestamp head */
  if (p[4] != '-') return msg;
  for (i = 0; i < 3; i++) { /* timestamp, level, subsystem */
    while (*p != '\0' && *p != ' ') p++;
    while (*p == ' ') p++;
  }
  return p;
}

void tui_events_log(tui_app *a, int level, const char *msg) {
  tui_ev *e;
  char name[40];
  uint64_t back, lo;

  msg = log_message(msg != NULL ? msg : "");
  if (msg[0] == '\0') return;
  snprintf(name, sizeof name, "%.39s", msg);

  /* The ⁂ astools registry re-scan repeats the same warnings every few
   * seconds: a repeated line counts up on its earlier row. */
  lo = a->evs.seq > 32 ? a->evs.seq - 32 : 0;
  for (back = a->evs.seq; back > lo; back--) {
    tui_ev *prev = &a->evs.ev[(back - 1) % TUI_EV_CAP];
    if (prev->ok < 0 && strcmp(prev->name, name) == 0) {
      prev->repeats++;
      snprintf(prev->extra, sizeof prev->extra, "x%d", prev->repeats + 1);
      a->dirty = 1;
      return;
    }
  }
  e = ev_push(&a->evs);
  memcpy(e->name, name, sizeof name);
  e->red = level <= ASNGN_LOG_ERROR;
  a->dirty = a->structural = 1;
}

/* ── pane rendering ───────────────────────────────────────────────────── */

const char *const TUI_PANE_NAME[PANE_COUNT] = {"stats", "info", "monitor"};

/* A pane is written top to bottom; what does not fit is left out. */
typedef struct {
  tui_app   *a;
  tui_frame *f;
  int x, y, w, h, row;
} pane;

static int cells(const char *s) { return tui_u8_count(s, strlen(s)); }

static void line(pane *p, const char *text, uint8_t fg) {
  if (p->row < p->h)
    d_putn(p->f, p->x, p->y + p->row, text, p->w, fg, TBG_DEFAULT, 0);
  p->row++;
}

/* A section title, after an empty row unless it opens the pane. */
static void head(pane *p, const char *title) {
  if (p->row > 0) p->row++;
  line(p, title, TFG_DIM);
}

/* The label dim on the left, the value on the right. */
static void kv(pane *p, const char *label, const char *value, uint8_t fg) {
  int vw = cells(value), vx;
  if (vw > p->w) vw = p->w;
  vx = p->x + p->w - vw;
  if (p->row < p->h) {
    d_putn(p->f, p->x, p->y + p->row, label, p->w - vw - 1 > 0 ? p->w - vw - 1 : 0,
           TFG_DIM, TBG_DEFAULT, 0);
    d_putn(p->f, vx, p->y + p->row, value, vw, fg, TBG_DEFAULT, 0);
  }
  p->row++;
}

static void kv_count(pane *p, const char *label, long long v) {
  char n[16];
  tui_fmt_count(n, sizeof n, v);
  kv(p, label, n, TFG_DEFAULT);
}

static void kv_n(pane *p, const char *label, size_t v) {
  char n[24];
  snprintf(n, sizeof n, "%zu", v);
  kv(p, label, n, TFG_DEFAULT);
}

/* A path cut to `room` cells: the home folder as "~", then its end. */
static void fit_path(pane *p, const char *path, int room, char *out, size_t out_n) {
  const char *home = getenv("HOME");
  char full[ASNGN_WORKSPACE_PATH_MAX + 4];
  size_t hn = home != NULL ? strlen(home) : 0;
  if (hn > 1 && strncmp(path, home, hn) == 0 && (path[hn] == '/' || path[hn] == '\0'))
    snprintf(full, sizeof full, "~%s", path + hn);
  else
    snprintf(full, sizeof full, "%s", path);
  if (cells(full) <= room) {
    snprintf(out, out_n, "%s", full);
  } else {
    const char *tail = full + strlen(full);
    int keep = room - cells(p->a->theme.ellipsis);
    while (keep > 0 && tail > full) {
      tail--;
      if (((unsigned char)*tail & 0xC0) != 0x80) keep--;
    }
    snprintf(out, out_n, "%s%s", p->a->theme.ellipsis, tail);
  }
}

/* ── stats: tokens ── */

static void pane_stats(pane *p) {
  tui_app *a = p->a;
  char text[64];
  head(p, "SESSION");
  if (a->sstats_ok) {
    kv_n(p, "turns", a->sstats.turns);
    kv_count(p, "tok in", (long long)a->sstats.tokens_prompt);
    kv_count(p, "tok out", (long long)a->sstats.tokens_gen);
    kv_count(p, "tok saved", (long long)a->sstats.tokens_saved);
    kv_count(p, "last prompt", (long long)a->sstats.last_prompt_tokens);
    if (a->budget_session > 0) {
      snprintf(text, sizeof text, "%lld%%", a->sstats.spent_tokens * 100 / a->budget_session);
      kv(p, "budget", text,
         (double)a->sstats.spent_tokens >= a->warn_at * (double)a->budget_session ? TFG_AMBER
                                                                                 : TFG_DEFAULT);
    }
  }

  head(p, "RUN");
  if (p->row < p->h) {
    int i, max = 1, cx = p->x + p->w - (a->spark_n > 0 ? a->spark_n : 1);
    d_put(p->f, p->x, p->y + p->row, "tok/turn", TFG_DIM, TBG_DEFAULT, 0);
    for (i = 0; i < a->spark_n; i++)
      if (a->spark[i] > max) max = a->spark[i];
    for (i = 0; i < a->spark_n; i++) {
      int lvl = (a->spark[i] * 4) / (max + 1);
      cx += d_put(p->f, cx, p->y + p->row, a->theme.spark[lvl > 3 ? 3 : lvl], TFG_ACCENT,
                  TBG_DEFAULT, 0);
    }
    if (a->spark_n == 0) d_put(p->f, cx, p->y + p->row, "-", TFG_DIM, TBG_DEFAULT, 0);
  }
  p->row++;
  kv_count(p, "tok aux", a->aux_tokens);
  if (a->stats_ok) {
    kv_n(p, "cache hit", a->stats.cache_hits);
    kv_n(p, "cache adapt", a->stats.cache_adapts);
    kv_n(p, "cache miss", a->stats.cache_misses);
    kv_n(p, "guard stops", a->stats.guard_trips);
  }

  head(p, "ALL SESSIONS");
  if (a->consumption_ok) {
    kv_count(p, "tok today", (long long)a->consumption.today.charged_tokens);
    kv_count(p, "tok total", (long long)a->consumption.lifetime.charged_tokens);
    kv_count(p, "calls", (long long)a->consumption.lifetime.calls);
  } else {
    line(p, "journal unreadable", TFG_AMBER);
  }
}

/* ── info: the models and the configuration ── */

static void pane_info(pane *p) {
  tui_app *a = p->a;
  const tui_theme *th = &a->theme;
  char text[ASNGN_WORKSPACE_PATH_MAX + 8];

  head(p, "MODELS");
  for (size_t i = 0; i < a->models_n && p->row < p->h; i++) {
    const asngn_model_info *m = &a->models[i];
    int cx = p->x, y = p->y + p->row;
    cx += d_put(p->f, cx, y, m->resident ? th->dot_on : th->dot_off,
                m->resident ? TFG_ACCENT : TFG_DIM, TBG_DEFAULT, 0);
    cx += d_put(p->f, cx, y, " ", TFG_DIM, TBG_DEFAULT, 0);
    cx += d_putn(p->f, cx, y, m->id, 8, TFG_BRIGHT, TBG_DEFAULT, 0);
    cx += d_put(p->f, cx, y, " ", TFG_DIM, TBG_DEFAULT, 0);
    d_putn(p->f, cx, y, m->file, p->x + p->w - cx, TFG_DEFAULT, TBG_DEFAULT, 0);
    p->row++;
    snprintf(text, sizeof text, "  %s", m->embedding ? "embedder" : m->roles);
    line(p, text, TFG_DIM);
  }
  if (a->models_n == 0) line(p, "none", TFG_DIM);

  head(p, "CONFIG");
  kv(p, "mode", asngn_usage_mode_name(a->usage_mode), TFG_DEFAULT);
  kv(p, "safety", asngn_security_profile_name(a->security_profile), TFG_DEFAULT);
  kv(p, "confirm", tui_confirm_mode_name(a), TFG_DEFAULT);
  kv(p, "secrets", a->redact_on ? "hidden" : "shown", a->redact_on ? TFG_DEFAULT : TFG_AMBER);
  kv(p, "detail",
     a->detail == ASNGN_DETAIL_TERSE ? "terse" : a->detail == ASNGN_DETAIL_NORMAL ? "normal"
     : a->detail == ASNGN_DETAIL_RICH ? "rich" : "auto", TFG_DEFAULT);
  if (a->project_dir[0] != '\0') {
    fit_path(p, a->project_dir, p->w - 7, text, sizeof text);
    kv(p, "folder", text, TFG_DEFAULT);
    if (a->ws_ok && a->ws.branch[0] != '\0') kv(p, "git", a->ws.branch, TFG_DEFAULT);
    if (a->ws_ok && a->ws.build_adapter[0] != '\0')
      kv(p, "build", a->ws.build_adapter, TFG_DEFAULT);
  } else {
    kv(p, "folder", "none", TFG_DIM);
  }
}

/* ── monitor: the tools called and the memory ── */

static void draw_row(pane *p, const tui_ev *e) {
  const tui_theme *th = &p->a->theme;
  int y = p->y + p->row, ew = cells(e->extra);
  if (p->row < p->h) {
    d_put(p->f, p->x, y, e->ok == 1 ? th->check : e->ok == 0 ? th->cross : th->marker,
          e->red ? TFG_RED : e->ok < 0 ? TFG_AMBER : TFG_ACCENT, TBG_DEFAULT, 0);
    d_putn(p->f, p->x + 2, y, e->name, p->w - 3 - ew, e->red ? TFG_RED : TFG_DEFAULT,
           TBG_DEFAULT, 0);
    d_put(p->f, p->x + p->w - ew, y, e->extra, TFG_DIM, TBG_DEFAULT, 0);
  }
  p->row++;
}

static void pane_monitor(pane *p) {
  tui_app *a = p->a;
  char text[64], ago[16];
  int memory_rows = a->mod_ok && a->mods.asper_ok ? 8 : 3;

  head(p, "TOOLS");
  if (!a->mod_ok || !a->mods.astools_ok) {
    line(p, "off", TFG_DIM);
  } else {
    uint64_t seq = a->evs.seq, i = seq > TUI_EV_CAP ? seq - TUI_EV_CAP : 0;
    int room, n = 0;
    snprintf(text, sizeof text, "%zu/%zu", a->mods.tools_enabled, a->mods.tools_total);
    kv(p, "on", text, TFG_DEFAULT);
    kv_n(p, "calls", a->mods.tool_invocations);
    kv_n(p, "failed", a->mods.tool_failed);
    kv_n(p, "denied", a->mods.tool_denied);
    /* the last calls and warnings, newest at the bottom, above the memory */
    room = p->h - p->row - memory_rows;
    for (; i < seq; i++) n += ev_at(&a->evs, i) != NULL;
    for (i = seq > TUI_EV_CAP ? seq - TUI_EV_CAP : 0; i < seq; i++) {
      const tui_ev *e = ev_at(&a->evs, i);
      if (e == NULL) continue;
      if (n-- <= room) draw_row(p, e);
    }
  }

  head(p, "MEMORY");
  if (!a->mod_ok || !a->mods.asper_ok) {
    line(p, "off", TFG_DIM);
    return;
  }
  kv_n(p, "about you", a->mods.mem_identity);
  kv_n(p, "facts", a->mods.mem_context);
  kv_n(p, "project", a->mods.mem_project);
  kv_n(p, "retired", a->mods.mem_deprecated);
  if (a->sstats_ok) kv_count(p, "tok in prompts", (long long)a->sstats.tokens_memory);
  tui_fmt_ago(ago, sizeof ago, a->mods.mem_last_cycle_at);
  kv(p, "curated", ago, TFG_DEFAULT);
}

void panes_draw(tui_app *a, tui_frame *f, int x, int y, int w, int h) {
  const tui_theme *th = &a->theme;
  pane p = {a, f, x + 2, y + 1, w - 4, h - 2, 0};
  int tx = x + 1, i;
  if (w < 24 || h < 4) return;
  d_box(f, x, y, w, h, th, 0, TFG_DIM, 0);
  /* every view in the title, the open one lit: Tab moves along them */
  for (i = 0; i < PANE_COUNT && tx < x + w - 2; i++) {
    tx += d_put(f, tx, y, " ", TFG_DIM, TBG_DEFAULT, 0);
    tx += d_putn(f, tx, y, TUI_PANE_NAME[i], x + w - 2 - tx, i == a->pane ? TFG_ACCENT : TFG_DIM,
                 TBG_DEFAULT, i == a->pane ? TA_BOLD : 0);
  }
  d_put(f, tx, y, " ", TFG_DIM, TBG_DEFAULT, 0);
  switch (a->pane) {
  case PANE_STATS: pane_stats(&p); break;
  case PANE_INFO: pane_info(&p); break;
  default: pane_monitor(&p); break;
  }
}
