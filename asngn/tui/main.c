/*
 * main.c — the terminal mode of asterism: argument parsing, the
 * event loop and the actions of the menu.
 *
 * Threading contract: ⁂ asngn callbacks (tokens, events, log) fire
 * on engine threads. They only append to the mutex-guarded queue and
 * write one byte down the self-pipe; the main loop polls stdin plus the
 * pipe, drains the queue, updates state, and renders. asngn_* is never
 * called from inside a callback.
 *
 * INTERNAL-HEADER EXCEPTION: this file includes "asngn_internal.h" for
 * what the public API does not expose: (a) the confirmation policy
 * c->cfg.autoconfirm, set by the settings window; (b) a read-only snapshot of the TUI/budget config (tui.theme,
 * tui.truecolor, tui.inspector, budgets.session, budgets.warn_at) and of the
 * open session's redaction and answer-continuation state; (c) the engine root and the xCDN
 * helpers, to keep what the user chose on screen in <root>/tui.xcdn.
 * Everything else goes strictly through asngn.h.
 *
 * MIT License — per aspera ad astra.
 */

#include "tui.h" /* first: defines the feature-test macros */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <io.h>
#define asngn_tty_in() _isatty(_fileno(stdin))
#define asngn_tty_out() _isatty(_fileno(stdout))
#else
#include <unistd.h>
#define asngn_tty_in() isatty(STDIN_FILENO)
#define asngn_tty_out() isatty(STDOUT_FILENO)
#endif

#include "asngn_internal.h" /* see the exception note above */
#include "modes.h"
#include "xcdn.h"

/* ── small utilities ──────────────────────────────────────────────────── */

static long long now_ms(void) { return tui_now_ms(); }

static void refresh_stats(tui_app *a) {
  if (a->ctx == NULL) return;
  a->stats_ok = asngn_get_stats(a->ctx, &a->stats) == ASNGN_OK;
  a->consumption_ok = asngn_get_consumption(a->ctx, &a->consumption) == ASNGN_OK;
  a->mod_ok = asngn_get_module_stats(a->ctx, &a->mods) == ASNGN_OK;
  if (a->ses != NULL)
    a->sstats_ok =
        asngn_session_get_stats(a->ses, &a->sstats) == ASNGN_OK;
  if (asngn_get_models(a->ctx, a->models,
                       sizeof a->models / sizeof a->models[0],
                       &a->models_n) != ASNGN_OK)
    a->models_n = 0;
  if (a->models_n > sizeof a->models / sizeof a->models[0])
    a->models_n = sizeof a->models / sizeof a->models[0];
  if (a->ses != NULL) {
    a->ws_ok = asngn_session_workspace(a->ses, &a->ws) == ASNGN_OK;
  }
}

/* Replay the open session's transcript into the chat pane so the
 * conversation is always readable from the top — on startup and after
 * every session switch. */
static void chat_replay(tui_app *a) {
  asngn_transcript_entry *ents = NULL;
  size_t n = 0, i;
  if (asngn_session_transcript(a->ses, &ents, &n) != ASNGN_OK) {
    chat_systemf(&a->chat, "history unavailable: %s",
                 asngn_last_error(a->ctx));
    return;
  }
  for (i = 0; i < n; i++) {
    chat_entry *e = chat_push(&a->chat,
                              strcmp(ents[i].role, "user") == 0
                                  ? CHAT_USER
                                  : CHAT_ASSISTANT);
    if (e == NULL) break;
    chat_append(&a->chat, e, ents[i].text, strlen(ents[i].text));
    e->turn = ents[i].turn;
    if (ents[i].role[0] == 'a') a->last_turn = ents[i].turn;
  }
  if (n > 0)
    chat_systemf(&a->chat, "%zu turns restored from the transcript", n);
  asngn_free(ents);
}

/* ── engine callbacks: queue-only, engine threads ────────────────────── */

static void cb_stream(const asngn_stream_event *event, void *ud) {
  tui_app *a = ud;
  if (event == NULL || event->text == NULL) return;
  tui_queue_push(&a->q, TMSG_STREAM, (int)event->kind, event->text);
}

static void cb_event(const char *event_xcdn, void *ud) {
  tui_app *a = ud;
  tui_queue_push(&a->q, TMSG_EVENT, 0, event_xcdn);
}

static void cb_log(int level, const char *msg, void *ud) {
  tui_app *a = ud;
  if (level <= ASNGN_LOG_WARN) /* WARN + ERROR go to the monitor view */
    tui_queue_push(&a->q, TMSG_LOG, level, msg);
}

/* ── frame rendering ─────────────────────────────────────────────────── */

static void header_budget(tui_app *a, tui_frame *f, int *x) {
  const tui_theme *th = &a->theme;
  long long budget = a->budget_session;
  if (budget <= 0) {
    *x += d_put(f, *x, 0, th->ascii ? "inf" : "\xE2\x88\x9E", TFG_DIM,
                TBG_DEFAULT, TA_DIM);
    return;
  }
  {
    long long spent = a->sstats_ok ? a->sstats.spent_tokens : 0;
    double frac = (double)spent / (double)budget;
    int filled = (int)(frac * 10.0 + 0.5);
    uint8_t fg = TFG_ACCENT;
    int i;
    char pct[16];
    if (filled > 10) filled = 10;
    if (filled < 0) filled = 0;
    if (frac >= 1.0) fg = TFG_RED;
    else if (frac >= a->warn_at) fg = TFG_AMBER;
    for (i = 0; i < 10; i++)
      *x += d_put(f, *x, 0, i < filled ? th->bar_full : th->bar_empty,
                  i < filled ? fg : TFG_DIM, TBG_DEFAULT, 0);
    snprintf(pct, sizeof pct, " %d%%", (int)(frac * 100.0 + 0.5));
    *x += d_put(f, *x, 0, pct, TFG_DIM, TBG_DEFAULT, 0);
  }
}

static void render_header(tui_app *a, tui_frame *f) {
  const tui_theme *th = &a->theme;
  int x = 0;
  char buf[64];
  d_cell(f, 0, 0, th->tl, TFG_DIM, TBG_DEFAULT, 0);
  d_hline(f, 1, 0, f->w - 2, th->hline, TFG_DIM, 0);
  d_cell(f, f->w - 1, 0, th->tr, TFG_DIM, TBG_DEFAULT, 0);
  x = 1;
  x += d_put(f, x, 0, " ", TFG_DIM, TBG_DEFAULT, 0);
  x += d_put(f, x, 0, "asterism", TFG_ACCENT, TBG_DEFAULT, TA_BOLD);
  x += d_put(f, x, 0, " ", TFG_DIM, TBG_DEFAULT, 0);
  x += d_put(f, x, 0, th->star, TFG_ACCENT, TBG_DEFAULT, 0);
  x += d_put(f, x, 0, " ", TFG_DIM, TBG_DEFAULT, 0);
  if (a->project[0] != '\0') { /* project/session; a chat has no project */
    x += d_putn(f, x, 0, a->project, 20, TFG_ACCENT, TBG_DEFAULT, 0);
    x += d_put(f, x, 0, "/", TFG_DIM, TBG_DEFAULT, 0);
  }
  x += d_putn(f, x, 0, a->slug, 24, TFG_BRIGHT, TBG_DEFAULT, 0);
  snprintf(buf, sizeof buf, " %s %s/%s %s ", th->bullet,
           asngn_usage_mode_name(a->usage_mode),
           asngn_security_profile_name(a->security_profile), th->bullet);
  x += d_put(f, x, 0, buf, TFG_DIM, TBG_DEFAULT, 0);
  header_budget(a, f, &x);
  snprintf(buf, sizeof buf, " %s tok %zu ", th->bullet,
           a->stats_ok ? a->stats.tokens_prompt + a->stats.tokens_gen : 0);
  x += d_put(f, x, 0, buf, TFG_DIM, TBG_DEFAULT, 0);
}

static void render_status(tui_app *a, tui_frame *f) {
  const tui_theme *th = &a->theme;
  int y = f->h - 1;
  int x;
  char buf[128], cnt[16];
  double tps = 0.0;
  d_cell(f, 0, y, th->bl, TFG_DIM, TBG_DEFAULT, 0);
  d_hline(f, 1, y, f->w - 2, th->hline, TFG_DIM, 0);
  d_cell(f, f->w - 1, y, th->br, TFG_DIM, TBG_DEFAULT, 0);
  x = 1;
  x += d_put(f, x, y, " ", TFG_DIM, TBG_DEFAULT, 0);
  if (a->task != NULL || a->now_what[0] != '\0') {
    x += d_put(f, x, y, th->spinner[a->spin % th->spinner_n], TFG_ACCENT,
               TBG_DEFAULT, 0);
    x += d_put(f, x, y, " ", TFG_DIM, TBG_DEFAULT, 0);
  }

  /* where the turn is: the step of its plan, what happens now, for how long */
  if (a->task != NULL && a->plan_n > 0 && a->plan_cur <= a->plan_n) {
    snprintf(buf, sizeof buf, "step %d/%d %s ", a->plan_cur, a->plan_n, th->bullet);
    x += d_put(f, x, y, buf, TFG_BRIGHT, TBG_DEFAULT, 0);
  }
  if (a->task != NULL && a->act[0] != '\0') {
    long long el = (now_ms() - a->act_t0_ms) / 1000;
    if (el >= 60)
      snprintf(buf, sizeof buf, "%s %lldm%02llds %s ", a->act, el / 60, el % 60, th->bullet);
    else
      snprintf(buf, sizeof buf, "%s %llds %s ", a->act, el, th->bullet);
    x += d_put(f, x, y, buf, TFG_ACCENT, TBG_DEFAULT, 0);
  } else if (a->now_what[0] != '\0') {
    long long el = (now_ms() - a->now_t0_ms) / 1000;
    snprintf(buf, sizeof buf, "%s %llds %s ", a->now_what, el,
             th->bullet);
    x += d_put(f, x, y, buf, TFG_ACCENT, TBG_DEFAULT, 0);
  }

  /* generation speed: live while streaming, last answer call after */
  if (a->task != NULL && a->live_tokens >= 5 && a->live_t0_ms > 0) {
    long long el = now_ms() - a->live_t0_ms;
    if (el >= 500) tps = (double)a->live_tokens * 1000.0 / (double)el;
  } else if (a->task == NULL && a->tps_last > 0.0) {
    tps = a->tps_last;
  }

  if (a->task != NULL) {
    /* streamed tokens of the running turn */
    tui_fmt_count(cnt, sizeof cnt, (long long)a->live_tokens);
    snprintf(buf, sizeof buf, "%s tok %s ", cnt, th->bullet);
    x += d_put(f, x, y, buf, TFG_BRIGHT, TBG_DEFAULT, 0);
  }
  if (tps > 0.0) {
    snprintf(buf, sizeof buf, "%.1f tok/s %s ", tps, th->bullet);
    x += d_put(f, x, y, buf, TFG_DIM, TBG_DEFAULT, 0);
  }
  if (a->sstats_ok) {
    /* whole-conversation spend (prompt+gen, from the ledger) and the
     * share the ⁂ asper memory zone took of it */
    tui_fmt_count(cnt, sizeof cnt,
                  (long long)(a->sstats.tokens_prompt +
                              a->sstats.tokens_gen));
    snprintf(buf, sizeof buf, "conv %s tok %s ", cnt, th->bullet);
    x += d_put(f, x, y, buf, TFG_DIM, TBG_DEFAULT, 0);
    tui_fmt_count(cnt, sizeof cnt, (long long)a->sstats.tokens_memory);
    snprintf(buf, sizeof buf, "mem %s tok %s ", cnt, th->bullet);
    x += d_put(f, x, y, buf, TFG_DIM, TBG_DEFAULT, 0);
  }
  if (a->task != NULL) snprintf(buf, sizeof buf, "Esc cancel %s C-x menu ", th->bullet);
  else snprintf(buf, sizeof buf, "C-x menu %s F1 keys ", th->bullet);
  x += d_put(f, x, y, buf, TFG_DIM, TBG_DEFAULT, 0);
}

/* The plan stays in view above the input while its turn runs: a few steps
 * around the one in progress. Returns the rows it needs. */
static int plan_rows(const tui_app *a, int chat_h) {
  int rows;
  if (a->plan_n <= 0 || (a->task == NULL && a->plan_cur > a->plan_n)) return 0;
  rows = (a->plan_n < 6 ? a->plan_n : 6) + 1;
  return chat_h - rows >= 4 ? rows : 0;
}

static void plan_draw(tui_app *a, tui_frame *f, int y, int rows) {
  const tui_theme *th = &a->theme;
  char head[40];
  int shown = rows - 1, first, i;
  int done = a->plan_cur > a->plan_n ? a->plan_n : a->plan_cur - 1;
  if (rows <= 0) return;
  d_cell(f, 0, y, th->sep_l, TFG_DIM, TBG_DEFAULT, 0);
  d_hline(f, 1, y, f->w - 2, th->hline, TFG_DIM, 0);
  d_cell(f, f->w - 1, y, th->sep_r, TFG_DIM, TBG_DEFAULT, 0);
  snprintf(head, sizeof head, " %s %s %d of %d done ",
           a->task ? "plan" : "turn ended", th->bullet, done, a->plan_n);
  d_put(f, 2, y, head, TFG_ACCENT, TBG_DEFAULT, 0);
  first = a->plan_cur - 1 - shown / 2;
  if (first > a->plan_n - shown) first = a->plan_n - shown;
  if (first < 0) first = 0;
  for (i = 0; i < shown && first + i < a->plan_n; i++) {
    int n = first + i + 1, x = 2;
    char num[16];
    if (n < a->plan_cur) {
      x += d_put(f, x, y + 1 + i, th->ascii ? "x " : "\xE2\x9C\x93 ", TFG_DIM, TBG_DEFAULT, 0);
    } else if (n == a->plan_cur) {
      x += d_put(f, x, y + 1 + i, th->prompt, TFG_ACCENT, TBG_DEFAULT, TA_BOLD);
      x += d_put(f, x, y + 1 + i, " ", TFG_DEFAULT, TBG_DEFAULT, 0);
    } else {
      x += d_put(f, x, y + 1 + i, "  ", TFG_DIM, TBG_DEFAULT, 0);
    }
    snprintf(num, sizeof num, "%d. ", n);
    x += d_put(f, x, y + 1 + i, num, n == a->plan_cur ? TFG_BRIGHT : TFG_DIM, TBG_DEFAULT, 0);
    d_putn(f, x, y + 1 + i, a->plan[n - 1], f->w - 2 - x,
           n == a->plan_cur ? TFG_BRIGHT : n < a->plan_cur ? TFG_DIM : TFG_DEFAULT, TBG_DEFAULT,
           n == a->plan_cur ? TA_BOLD : 0);
  }
}

void tui_render_frame(tui_app *a, tui_frame *f, int *cx, int *cy) {
  const tui_theme *th = &a->theme;
  ed_row rows[512];
  int nrows, crow = 0, ccol = 0;
  int ed_w, input_rows, sep_row, y;
  *cx = *cy = -1;

  d_clear(f);
  if (f->w < 24 || f->h < 7) {
    d_put(f, 0, 0, "asterism: window too small", TFG_DIM, TBG_DEFAULT, 0);
    return;
  }

  ed_w = f->w - 6; /* "| > " … " |" */
  nrows = ed_layout(&a->ed, ed_w, rows,
                    (int)(sizeof rows / sizeof rows[0]), &crow, &ccol);
  input_rows = nrows;
  if (input_rows < TUI_ED_VIEW_MIN) input_rows = TUI_ED_VIEW_MIN;
  if (input_rows > TUI_ED_VIEW_MAX) input_rows = TUI_ED_VIEW_MAX;
  sep_row = f->h - 2 - input_rows;
  if (sep_row < 2) {
    sep_row = 2;
    input_rows = f->h - 4;
    if (input_rows < 1) input_rows = 1;
  }

  render_header(a, f);
  for (y = 1; y < f->h - 1; y++) {
    d_cell(f, 0, y, th->vline, TFG_DIM, TBG_DEFAULT, 0);
    d_cell(f, f->w - 1, y, th->vline, TFG_DIM, TBG_DEFAULT, 0);
  }
  d_cell(f, 0, sep_row, th->sep_l, TFG_DIM, TBG_DEFAULT, 0);
  d_hline(f, 1, sep_row, f->w - 2, th->hline, TFG_DIM, 0);
  d_cell(f, f->w - 1, sep_row, th->sep_r, TFG_DIM, TBG_DEFAULT, 0);

  /* The sessions sidebar on the left, the chat, the inspector on the
   * right. The chat keeps at least 40 columns: next to the sidebar the
   * inspector shows only when there is room for all three. On a narrow
   * screen the sidebar takes the chat's place while it has the keys. */
  {
    int chat_h = sep_row - 1;
    int chat_x = 2, chat_w = f->w - 4;
    int plan_h = plan_rows(a, chat_h);
    int wide = f->w >= 64;
    int show_nav;
    chat_h -= plan_h;
    show_nav = a->nav.on && chat_h >= 6 && (wide || a->nav.focus);
    if (show_nav && !wide) {
      nav_draw(a, f, 2, 1, chat_w, chat_h);
    } else {
      int show_insp;
      if (show_nav) {
        nav_draw(a, f, 2, 1, TUI_NAV_W, chat_h);
        chat_x += TUI_NAV_W + 1;
        chat_w -= TUI_NAV_W + 1;
      }
      show_insp = a->sidebar_on && chat_h >= 4 &&
                  chat_w - (TUI_INSPECTOR_W + 1) >= (show_nav ? 40 : 30);
      if (show_insp) chat_w -= TUI_INSPECTOR_W + 1;
      chat_draw(&a->chat, f, th, chat_x, 1, chat_w, chat_h);
      if (show_insp)
        panes_draw(a, f, f->w - 2 - TUI_INSPECTOR_W, 1, TUI_INSPECTOR_W, chat_h);
    }
    plan_draw(a, f, 1 + chat_h, plan_h);
  }

  /* Input editor: always at least three rows, growing to six. Longer
   * input lives in a viewport that follows the cursor; the edge marks
   * make hidden rows explicit. */
  {
    int wstart;
    int max_start = nrows - input_rows;
    int r;
    if (max_start < 0) max_start = 0;
    if (!a->ed.view_manual) {
      a->ed.view_top = crow >= input_rows ? crow - input_rows + 1 : 0;
    }
    if (a->ed.view_top < 0) a->ed.view_top = 0;
    if (a->ed.view_top > max_start) a->ed.view_top = max_start;
    a->ed.view_rows = input_rows;
    a->ed.view_total = nrows;
    wstart = a->ed.view_top;
    for (r = 0; r < input_rows; r++) {
      int ry = sep_row + 1 + r;
      int er = wstart + r;
      int tx = 2;
      if (r == 0) {
        tx += d_put(f, 2, ry, th->prompt, TFG_ACCENT, TBG_DEFAULT,
                    TA_BOLD);
        tx += d_put(f, tx, ry, " ", TFG_DEFAULT, TBG_DEFAULT, 0);
      } else {
        tx = 4;
      }
      if (er < nrows && er < (int)(sizeof rows / sizeof rows[0])) {
        char line[1024];
        size_t n = rows[er].end - rows[er].start;
        if (n > sizeof line - 1) n = sizeof line - 1;
        memcpy(line, a->ed.buf + rows[er].start, n);
        line[n] = '\0';
        d_putn(f, 4, ry, line, ed_w, TFG_DEFAULT, TBG_DEFAULT, 0);
      }
      if (er == crow) {
        *cx = 4 + ccol;
        *cy = ry;
      }
    }
    if (wstart > 0)
      d_put(f, f->w - 2, sep_row + 1, th->ascii ? "^" : "↑",
            TFG_ACCENT, TBG_DEFAULT, TA_DIM);
    if (wstart + input_rows < nrows)
      d_put(f, f->w - 2, sep_row + input_rows, th->newmark,
            TFG_ACCENT, TBG_DEFAULT, TA_DIM);
  }

  render_status(a, f);

  if (a->nav.on && a->nav.focus) *cx = *cy = -1; /* the keys are not the prompt's */
  if (a->help_on) {
    modal_draw_help(a, f);
    *cx = *cy = -1;
  }
  if (a->perms.active) {
    modal_draw_perms(a, f);
    *cx = *cy = -1;
  }
  if (a->menu.active) {
    menu_draw(a, f);
    *cx = *cy = -1;
  }
  if (a->settings.active) {
    settings_draw(a, f);
    *cx = *cy = -1;
  }
  if (a->form.kind != FORM_NONE) {
    *cx = *cy = -1;
    form_draw(a, f, cx, cy);
  }
  if (a->confirm.active) {
    modal_draw_confirm(a, f);
    *cx = *cy = -1;
  }
}

/* ── the running turn, as the engine reports it ───────────────────────── */

static void act_set(tui_app *a, const char *fmt, const char *arg) {
  char next[sizeof a->act];
  snprintf(next, sizeof next, fmt, arg);
  if (strcmp(next, a->act) == 0) return;
  snprintf(a->act, sizeof a->act, "%s", next);
  a->act_t0_ms = now_ms();
}

/* Entries for calls the model is still writing sit at the end of the chat.
 * They are dropped once the engine reports what it did with the response. */
static void live_calls_drop(tui_app *a) {
  while (a->live_calls > 0 && a->chat.n > 0 && a->chat.e[a->chat.n - 1].live) {
    chat_pop(&a->chat);
    a->live_calls--;
  }
  a->live_calls = 0;
}

static void live_reset(tui_app *a) {
  a->think_idx = a->draft_idx = a->tool_idx = -1;
  a->live_calls = 0;
  a->resp_open = 0;
  a->act[0] = '\0';
}

/* One piece of a response arrived: count it, and start the count again
 * with each response so the speed shown is the model's, not the tools'. */
static void live_piece(tui_app *a) {
  if (!a->resp_open) {
    a->resp_open = 1;
    a->live_tokens = 0;
    a->live_t0_ms = now_ms();
  }
  a->live_tokens++;
}

static chat_entry *live_entry(tui_app *a, int *idx, chat_role role) {
  if (*idx < 0 || (size_t)*idx != a->chat.n - 1) {
    if (chat_push(&a->chat, role) == NULL) return NULL;
    *idx = (int)(a->chat.n - 1);
    a->structural = 1;
  }
  return &a->chat.e[*idx];
}

/* The call being written: its name, how much of it there is, and the end
 * of its arguments with JSON escapes undone so code reads as code. */
static void live_call_show(tui_app *a) {
  char text[sizeof a->call_tail + 160];
  size_t n, i;
  if (a->live_calls <= 0 || a->chat.n == 0) return;
  n = (size_t)snprintf(text, sizeof text, "writing %s", a->call_name);
  if (a->call_bytes >= 1000)
    n += (size_t)snprintf(text + n, sizeof text - n, " (%.1f kB)", (double)a->call_bytes / 1000.0);
  else if (a->call_bytes > 0)
    n += (size_t)snprintf(text + n, sizeof text - n, " (%zu bytes)", a->call_bytes);
  if (a->call_tail_n > 0) text[n++] = '\n';
  for (i = 0; i < a->call_tail_n && n + 2 < sizeof text; i++) {
    char ch = a->call_tail[i];
    if (ch == '\\' && i + 1 < a->call_tail_n) {
      char e = a->call_tail[++i];
      ch = e == 'n' ? '\n' : e == 't' ? ' ' : e;
    }
    text[n++] = ch;
  }
  text[n] = '\0';
  chat_set(&a->chat, &a->chat.e[a->chat.n - 1], text);
}

static void live_call_input(tui_app *a, const char *piece) {
  size_t n = strlen(piece);
  a->call_bytes += n;
  if (n >= sizeof a->call_tail) {
    piece += n - (sizeof a->call_tail - 1);
    n = sizeof a->call_tail - 1;
    a->call_tail_n = 0;
  }
  if (a->call_tail_n + n > sizeof a->call_tail - 1) {
    /* keep the newest half, cut at a character boundary */
    size_t drop = a->call_tail_n + n - (sizeof a->call_tail - 1) / 2;
    if (drop > a->call_tail_n) drop = a->call_tail_n;
    while (drop < a->call_tail_n && ((unsigned char)a->call_tail[drop] & 0xC0) == 0x80) drop++;
    memmove(a->call_tail, a->call_tail + drop, a->call_tail_n - drop);
    a->call_tail_n -= drop;
  }
  memcpy(a->call_tail + a->call_tail_n, piece, n);
  a->call_tail_n += n;
  live_call_show(a);
}

/* "[x] done step\n[>] step in progress\n[ ] step to do" */
static void plan_take(tui_app *a, const char *text) {
  char old[TUI_PLAN_MAX][TUI_PLAN_TEXT];
  int old_n = a->plan_n, same, i;
  chat_entry *e;
  memcpy(old, a->plan, sizeof old);
  a->plan_n = 0;
  a->plan_cur = 0;
  while (*text != '\0' && a->plan_n < TUI_PLAN_MAX) {
    size_t len = strcspn(text, "\n");
    if (len >= 4 && text[0] == '[' && text[2] == ']') {
      if (text[1] == '>') a->plan_cur = a->plan_n + 1;
      snprintf(a->plan[a->plan_n], TUI_PLAN_TEXT, "%.*s", (int)(len - 4), text + 4);
      a->plan_n++;
    }
    text += len;
    if (*text == '\n') text++;
  }
  if (a->plan_cur == 0) a->plan_cur = a->plan_n + 1; /* none in progress: all done */
  same = old_n == a->plan_n;
  for (i = 0; same && i < a->plan_n; i++) same = strcmp(old[i], a->plan[i]) == 0;
  e = chat_push(&a->chat, CHAT_PLAN);
  if (e == NULL) return;
  if (!same) { /* a new plan: show all of it once */
    char line[TUI_PLAN_TEXT + 16];
    for (i = 0; i < a->plan_n; i++) {
      snprintf(line, sizeof line, "%s%d. %s", i ? "\n" : "", i + 1, a->plan[i]);
      chat_append(&a->chat, e, line, strlen(line));
    }
  } else if (a->plan_cur > a->plan_n) {
    chat_set(&a->chat, e, "all steps done");
  } else {
    char line[TUI_PLAN_TEXT + 32];
    snprintf(line, sizeof line, "step %d of %d: %s", a->plan_cur, a->plan_n,
             a->plan[a->plan_cur - 1]);
    chat_set(&a->chat, e, line);
  }
}

static void stream_ingest(tui_app *a, asngn_stream_kind kind, const char *text) {
  chat_entry *e;
  a->dirty = 1;
  switch (kind) {
  case ASNGN_STREAM_OUTPUT:
    live_calls_drop(a);
    if (a->live_idx < 0 && a->draft_idx >= 0 && (size_t)a->draft_idx == a->chat.n - 1) {
      /* the text just watched is the answer: keep one copy of it */
      a->live_idx = a->draft_idx;
      a->chat.e[a->live_idx].role = CHAT_ASSISTANT;
      chat_set(&a->chat, &a->chat.e[a->live_idx], "");
    }
    a->draft_idx = -1;
    if (a->live_idx < 0 && chat_push(&a->chat, CHAT_ASSISTANT) != NULL)
      a->live_idx = (int)(a->chat.n - 1);
    if (a->live_idx >= 0)
      chat_append(&a->chat, &a->chat.e[a->live_idx], text, strlen(text));
    a->act[0] = '\0';
    a->structural = 1;
    break;
  case ASNGN_STREAM_THINKING:
    live_piece(a);
    e = live_entry(a, &a->think_idx, CHAT_REASONING);
    if (e != NULL) chat_append(&a->chat, e, text, strlen(text));
    act_set(a, "%s", "thinking");
    break;
  case ASNGN_STREAM_DRAFT:
    live_piece(a);
    e = live_entry(a, &a->draft_idx, CHAT_DRAFT);
    if (e != NULL) chat_append(&a->chat, e, text, strlen(text));
    act_set(a, "%s", "writing");
    break;
  case ASNGN_STREAM_TOOL_START:
    live_piece(a);
    e = chat_push(&a->chat, CHAT_TOOL);
    if (e == NULL) break;
    e->live = 1;
    a->live_calls++;
    a->call_bytes = 0;
    a->call_tail_n = 0;
    snprintf(a->call_name, sizeof a->call_name, "%s", text);
    live_call_show(a);
    act_set(a, "writing %s", a->call_name);
    a->structural = 1;
    break;
  case ASNGN_STREAM_TOOL_INPUT:
    live_piece(a);
    live_call_input(a, text);
    break;
  case ASNGN_STREAM_TOOL:
    live_calls_drop(a);
    a->resp_open = 0;
    e = chat_push(&a->chat, CHAT_TOOL);
    a->tool_idx = e != NULL ? (int)(a->chat.n - 1) : -1;
    if (e != NULL) chat_append(&a->chat, e, text, strlen(text));
    {
      char name[48];
      snprintf(name, sizeof name, "%.*s", (int)strcspn(text, " "), text);
      act_set(a, "running %s", name);
    }
    a->structural = 1;
    break;
  case ASNGN_STREAM_TOOL_RESULT:
    if (a->tool_idx >= 0 && (size_t)a->tool_idx < a->chat.n) {
      e = &a->chat.e[a->tool_idx];
      chat_append(&a->chat, e, "\n", 1);
      chat_append(&a->chat, e, text, strlen(text));
    }
    act_set(a, "%s", "waiting for the model");
    a->structural = 1;
    break;
  case ASNGN_STREAM_MODEL_WAIT:
    live_calls_drop(a);
    a->resp_open = 0;
    act_set(a, "%s", text);
    a->act_t0_ms = now_ms();
    a->live_tokens = 0;
    a->live_t0_ms = 0;
    a->structural = 1;
    break;
  case ASNGN_STREAM_PLAN:
    live_calls_drop(a);
    a->resp_open = 0;
    plan_take(a, text);
    act_set(a, "%s", "waiting for the model");
    a->structural = 1;
    break;
  case ASNGN_STREAM_REASONING:
  case ASNGN_STREAM_NOTICE:
    live_calls_drop(a);
    e = chat_push(&a->chat, kind == ASNGN_STREAM_NOTICE ? CHAT_NOTICE : CHAT_REASONING);
    if (e != NULL) chat_append(&a->chat, e, text, strlen(text));
    a->structural = 1;
    break;
  }
}

/* ── turn lifecycle ───────────────────────────────────────────────────── */

static void start_turn(tui_app *a, const char *text) {
  chat_entry *u = chat_push(&a->chat, CHAT_USER);
  asngn_submit_opts opts;
  asngn_err e;
  if (u != NULL) chat_append(&a->chat, u, text, strlen(text));
  a->live_idx = -1;
  live_reset(a);
  act_set(a, "%s", "waiting for the model");
  a->live_tokens = 0;
  a->live_t0_ms = 0;
  a->turn_guard_stop = 0;
  memset(&opts, 0, sizeof opts);
  opts.detail = a->detail;
  e = asngn_submit_stream(a->ses, text, &opts, cb_stream, a, &a->task);
  if (e != ASNGN_OK) {
    a->task = NULL;
    a->live_idx = -1;
    a->act[0] = '\0';
    if (e == ASNGN_ERR_BUSY && a->pending_n < TUI_PENDING_MAX) {
      /* Drop the echoed user; the retry re-echoes it after the fold. */
      a->chat.n--;
      free(a->chat.e[a->chat.n].text);
      /* the background fold owns the session for a moment: requeue at
       * the front and retry from the main loop */
      {
        char *dup = malloc(strlen(text) + 1);
        if (dup != NULL) {
          strcpy(dup, text);
          memmove(a->pending + 1, a->pending,
                  a->pending_n * sizeof a->pending[0]);
          a->pending[0] = dup;
          a->pending_n++;
          a->pending_retry_ms = now_ms() + 500;
          if (!a->fold_note) {
            a->fold_note = 1;
            chat_systemf(&a->chat, "engine is folding the session %s "
                         "message queued", a->theme.bullet);
          }
        }
      }
    } else {
      chat_systemf(&a->chat, "submit failed: %s %s %s", asngn_err_name(e),
                   a->theme.bullet, asngn_last_error(a->ctx));
    }
  } else {
    a->fold_note = 0;
  }
  a->dirty = a->structural = 1;
}

static void start_continuation(tui_app *a, int retry) {
  asngn_err e;
  if (a->task != NULL) return;
  a->live_idx = -1;
  live_reset(a);
  act_set(a, "%s", "waiting for the model");
  a->live_tokens = 0;
  a->live_t0_ms = 0;
  a->turn_guard_stop = 0;
  e = retry ? asngn_retry_stream(a->ses, cb_stream, a, &a->task)
            : asngn_more_stream(a->ses, cb_stream, a, &a->task);
  if (e != ASNGN_OK) {
    a->task = NULL;
    a->live_idx = -1;
    a->act[0] = '\0';
    chat_systemf(&a->chat, "%s failed: %s %s %s",
                 retry ? "retry" : "continue", asngn_err_name(e),
                 a->theme.bullet, asngn_last_error(a->ctx));
  }
  a->dirty = a->structural = 1;
}

static void check_task(tui_app *a) {
  asngn_turn_result r;
  asngn_err e;
  if (a->task == NULL) return;
  /* poll, never park: timeout 0 means wait-until-done (the MCP server
   * relies on that), and the engine only signals the task cv on
   * completion — a 0 here froze the whole UI for every silent stretch
   * of the turn (model loads, prompt evaluation) */
  e = asngn_task_wait(a->task, 1, &r);
  if (e == ASNGN_ERR_BUSY) return;
  asngn_task_free(a->task);
  a->task = NULL;
  tui_confirm_clear(a);
  /* Task completion is the authoritative lifecycle boundary.  The
   * terminal telemetry event normally clears this too, but the status bar
   * must never remain stuck if an event is dropped or malformed. */
  a->now_what[0] = '\0';
  live_calls_drop(a);
  live_reset(a);

  if (e == ASNGN_OK) {
    chat_entry *live;
    if (a->live_idx < 0) {
      live = chat_push(&a->chat, CHAT_ASSISTANT);
      if (live != NULL) a->live_idx = (int)(a->chat.n - 1);
    } else {
      live = &a->chat.e[a->live_idx];
    }
    if (live != NULL) {
      if (live->len == 0 && r.answer != NULL)
        chat_append(&a->chat, live, r.answer, strlen(r.answer));
      live->turn = r.turn;
      if (r.capped) {
        char b[40];
        snprintf(b, sizeof b, " [truncated %s Ctrl+X m]", a->theme.bullet);
        chat_badge(&a->chat, live, b);
      }
      if (r.clarify) chat_badge(&a->chat, live, " [clarify]");
      if (a->turn_guard_stop)
        chat_badge(&a->chat, live, " [step budget]");
    }
    a->last_turn = r.turn;
    snprintf(a->tier_last, sizeof a->tier_last, "%s", r.tier);
    asngn_turn_result_free(&r);
  } else if (e == ASNGN_ERR_CANCELLED) {
    chat_entry *live =
        a->live_idx >= 0 ? &a->chat.e[a->live_idx] : NULL;
    if (live != NULL) chat_badge(&a->chat, live, " [cancelled]");
  } else {
    chat_systemf(&a->chat, "turn failed: %s %s %s", asngn_err_name(e),
                 a->theme.bullet, asngn_last_error(a->ctx));
  }

  a->live_idx = -1;
  refresh_stats(a);
  if (a->nav.on) nav_build(a); /* this session is now the one used last */
  a->dirty = a->structural = 1;

  /* locally queued messages run next */
  if (a->pending_n > 0 && !a->quit) {
    char *next = a->pending[0];
    memmove(a->pending, a->pending + 1,
            (a->pending_n - 1) * sizeof a->pending[0]);
    a->pending_n--;
    start_turn(a, next);
    free(next);
  }
}

/* ── slash commands ──────────────────────────────────────────────────── */

static int busy_guard(tui_app *a) {
  if (a->task != NULL) {
    chat_systemf(&a->chat, "busy %s Esc cancels the running turn",
                 a->theme.bullet);
    return 1;
  }
  return 0;
}

/* The open session's project and, when registered, its folder. */
static void refresh_project(tui_app *a) {
  asngn_project_info p;
  snprintf(a->project, sizeof a->project, "%s", asngn_session_project_name(a->ses));
  a->project_dir[0] = '\0';
  if (a->project[0] != '\0' && asngn_project_get(a->ctx, a->project, &p) == ASNGN_OK)
    snprintf(a->project_dir, sizeof a->project_dir, "%s", p.path);
}

/* ── sessions and projects ────────────────────────────────────────────── */

/* The engine keeps the rule (asngn.h, "sessions"): a session belongs to one
 * project from the moment it is made and works in that project's folder; a
 * session made outside any project is a chat. This file only asks for it. */

#define BUSY_WHY "A turn is running: Esc stops it."

static int fail(char *err, size_t n, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  if (err != NULL && n > 0) vsnprintf(err, n, fmt, ap);
  va_end(ap);
  return -1;
}

static int session_exists(tui_app *a, const char *slug) {
  char **slugs = NULL;
  size_t n = 0, i;
  int found = 0;
  if (asngn_session_list(a->ctx, &slugs, &n) != ASNGN_OK) return 0;
  for (i = 0; i < n && !found; i++) found = strcmp(slugs[i], slug) == 0;
  asngn_strings_free(slugs, n);
  return found;
}

/* The session of a project used last ("" = of the chats, NULL = of all),
 * not counting `skip`. Returns 0 when there is none. */
static int session_latest(tui_app *a, const char *project, const char *skip,
                          char *out, size_t out_n) {
  char **slugs = NULL;
  size_t n = 0, i;
  long long best = -1;
  out[0] = '\0';
  if (asngn_session_list(a->ctx, &slugs, &n) != ASNGN_OK) return 0;
  for (i = 0; i < n; i++) {
    asngn_session_peek_info pi;
    long long at;
    if (skip != NULL && strcmp(slugs[i], skip) == 0) continue;
    if (asngn_session_peek(a->ctx, slugs[i], &pi) != ASNGN_OK) continue;
    if (project != NULL && strcmp(pi.project, project) != 0) continue;
    at = pi.last_turn_at > 0 ? pi.last_turn_at : pi.created_at;
    if (at > best) {
      best = at;
      snprintf(out, out_n, "%s", slugs[i]);
    }
  }
  asngn_strings_free(slugs, n);
  return out[0] != '\0';
}

/* What the screen keeps about the open session. */
static void session_snapshot(tui_app *a) {
  snprintf(a->slug, sizeof a->slug, "%s", asngn_session_slug(a->ses));
  (void)asngn_session_get_mode(a->ses, &a->usage_mode, &a->security_profile);
  a->redact_on = a->ses->redact_context ? 1 : 0; /* see the exception note */
  refresh_project(a);
  nav_expand(a, a->project, 1);
}

static void say_where(tui_app *a) {
  if (a->project[0] == '\0')
    chat_systemf(&a->chat, "chat %s no project, no folder", a->theme.bullet);
  else
    chat_systemf(&a->chat, "project %s %s working in %s", a->project,
                 a->theme.bullet, a->project_dir);
}

/* Make an opened session the one on screen. The chat is never lost:
 * coming back replays the full history from disk. */
static void session_adopt(tui_app *a, asngn_session *ns) {
  asngn_session_close(a->ses);
  a->ses = ns;
  session_snapshot(a);
  a->last_turn = 0;
  chat_free(&a->chat);
  chat_init(&a->chat);
  a->live_idx = -1;
  live_reset(a);
  a->plan_n = a->plan_cur = 0;
  chat_systemf(&a->chat, "session %s", a->slug);
  say_where(a);
  chat_replay(a);
  refresh_stats(a);
  a->nav.focus = 0; /* the next thing to do is to write */
  nav_build(a);
  nav_select(a, NAV_SESSION, a->slug);
  a->dirty = a->structural = 1;
}

int tui_session_switch(tui_app *a, const char *slug, char *err, size_t n) {
  asngn_session *ns = NULL;
  if (a->task != NULL) return fail(err, n, BUSY_WHY);
  if (strcmp(slug, a->slug) == 0) return 0;
  if (!session_exists(a, slug))
    return fail(err, n, "There is no session named %s.", slug);
  if (asngn_session_open(a->ctx, slug, &ns) != ASNGN_OK)
    return fail(err, n, "%s", asngn_last_error(a->ctx));
  session_adopt(a, ns);
  return 0;
}

int tui_session_create(tui_app *a, const char *name, const char *project,
                       char *err, size_t n) {
  asngn_session *ns = NULL;
  if (a->task != NULL) return fail(err, n, BUSY_WHY);
  if (name != NULL && name[0] == '\0') name = NULL; /* the engine makes one up */
  if (name != NULL && session_exists(a, name))
    return fail(err, n, "A session named %s exists already.", name);
  if (asngn_session_create(a->ctx, name, project != NULL && project[0] != '\0' ? project : NULL,
                           &ns) != ASNGN_OK)
    return fail(err, n, "%s", asngn_last_error(a->ctx));
  session_adopt(a, ns);
  return 0;
}

int tui_session_delete(tui_app *a, const char *slug, char *err, size_t n) {
  int focus = a->nav.focus;
  if (strcmp(slug, a->slug) == 0) { /* leave it first: its neighbour, or a new chat */
    char next[72];
    int rc;
    if (a->task != NULL) return fail(err, n, BUSY_WHY);
    if (session_latest(a, a->project, slug, next, sizeof next) ||
        session_latest(a, NULL, slug, next, sizeof next))
      rc = tui_session_switch(a, next, err, n);
    else
      rc = tui_session_create(a, NULL, "", err, n);
    if (rc != 0) return rc;
  }
  if (asngn_session_delete(a->ctx, slug) != ASNGN_OK)
    return fail(err, n, "%s", asngn_last_error(a->ctx));
  chat_systemf(&a->chat, "session %s deleted", slug);
  a->nav.focus = focus;
  nav_build(a);
  a->dirty = a->structural = 1;
  return 0;
}

int tui_project_open(tui_app *a, const char *name, char *err, size_t n) {
  char slug[72];
  asngn_project_info p;
  if (strcmp(a->project, name) == 0) { /* already in it */
    a->nav.focus = 0;
    return 0;
  }
  if (session_latest(a, name, NULL, slug, sizeof slug))
    return tui_session_switch(a, slug, err, n);
  if (asngn_project_get(a->ctx, name, &p) != ASNGN_OK)
    return fail(err, n, "There is no project named %s.", name);
  /* its first session takes the project's name when that is free */
  return tui_session_create(a, session_exists(a, name) ? NULL : name, name, err, n);
}

int tui_project_create(tui_app *a, const char *name, const char *folder,
                       char *err, size_t n) {
  asngn_project_info p;
  if (a->task != NULL) return fail(err, n, BUSY_WHY);
  if (name == NULL || name[0] == '\0') return fail(err, n, "The project needs a name.");
  if (asngn_project_add(a->ctx, name, folder != NULL && folder[0] != '\0' ? folder : NULL,
                        &p) != ASNGN_OK)
    return fail(err, n, "%s", asngn_last_error(a->ctx));
  return tui_project_open(a, p.name, err, n);
}

int tui_project_session_count(tui_app *a, const char *name) {
  char **slugs = NULL, in[65];
  size_t n = 0, i;
  int count = 0;
  if (asngn_session_list(a->ctx, &slugs, &n) != ASNGN_OK) return 0;
  for (i = 0; i < n; i++)
    if (asngn_session_manifest_project(a->ctx, slugs[i], in) == ASNGN_OK &&
        strcmp(in, name) == 0)
      count++;
  asngn_strings_free(slugs, n);
  return count;
}

int tui_project_remove(tui_app *a, const char *name, char *err, size_t n) {
  asngn_project_info p;
  int focus = a->nav.focus, gone;
  if (a->task != NULL) return fail(err, n, BUSY_WHY);
  if (asngn_project_get(a->ctx, name, &p) != ASNGN_OK)
    return fail(err, n, "%s", asngn_last_error(a->ctx));
  gone = tui_project_session_count(a, name);
  if (strcmp(a->project, name) == 0) { /* leave it first: the last chat, or a new one */
    char next[72];
    int rc = session_latest(a, "", NULL, next, sizeof next)
                 ? tui_session_switch(a, next, err, n)
                 : tui_session_create(a, NULL, "", err, n);
    if (rc != 0) return rc;
  }
  if (asngn_project_remove(a->ctx, name) != ASNGN_OK)
    return fail(err, n, "%s", asngn_last_error(a->ctx));
  chat_systemf(&a->chat, "project %s removed with its %d session%s %s its folder stays: %s",
               p.name, gone, gone == 1 ? "" : "s", a->theme.bullet, p.path);
  a->nav.focus = focus;
  refresh_project(a);
  nav_build(a);
  a->dirty = a->structural = 1;
  return 0;
}

/* Show the sidebar and give it the keys; from there, the same key hides it. */
static void sidebar_focus(tui_app *a) {
  if (!a->nav.on) a->prefs_dirty = 1;
  a->nav.on = a->nav.focus = 1;
  a->nav.note[0] = '\0';
  refresh_stats(a);
  nav_build(a);
  nav_select(a, NAV_SESSION, a->slug);
  a->dirty = a->structural = 1;
}

void tui_sidebar_toggle(tui_app *a) {
  if (a->nav.on && a->nav.focus) {
    a->nav.on = a->nav.focus = 0;
    a->prefs_dirty = 1;
    a->dirty = a->structural = 1;
  } else {
    sidebar_focus(a);
  }
}

/* ── tool permissions overlay ────────────────────────────────────────── */

/* Re-read the registry into the overlay, keeping the cursor on the same
 * tool when it survives the refresh. */
static void perms_refresh(tui_app *a) {
  tui_perms *p = &a->perms;
  asngn_tool_info *tools = NULL;
  size_t n = 0, i;
  char keep[64];
  keep[0] = '\0';
  if (p->cur >= 0 && (size_t)p->cur < p->n)
    snprintf(keep, sizeof keep, "%s", p->tools[p->cur].ref);
  if (asngn_tool_list(a->ctx, &tools, &n) != ASNGN_OK) {
    chat_systemf(&a->chat, "tool list failed: %s",
                 asngn_last_error(a->ctx));
    return;
  }
  asngn_free(p->tools);
  p->tools = tools;
  p->n = n;
  if (keep[0] != '\0')
    for (i = 0; i < n; i++)
      if (strcmp(tools[i].ref, keep) == 0) p->cur = (int)i;
  if (p->cur >= (int)n) p->cur = (int)n - 1;
  if (p->cur < 0) p->cur = 0;
  if (p->top > p->cur) p->top = p->cur;
}

static void perms_open(tui_app *a) {
  if (!a->mod_ok || !a->mods.astools_ok) {
    chat_systemf(&a->chat, "astools disabled %s no tools to manage",
                 a->theme.bullet);
    return;
  }
  perms_refresh(a);
  a->perms.active = 1;
}

static void perms_toggle(tui_app *a) {
  tui_perms *p = &a->perms;
  char ref[64];
  int want;
  if (p->cur < 0 || (size_t)p->cur >= p->n) return;
  snprintf(ref, sizeof ref, "%s", p->tools[p->cur].ref);
  want = !p->tools[p->cur].enabled;
  if (asngn_tool_enable(a->ctx, ref, want) != ASNGN_OK) {
    chat_systemf(&a->chat, "tool %s: %s", ref,
                 asngn_last_error(a->ctx));
    return;
  }
  perms_refresh(a);
  if (want && (size_t)p->cur < p->n &&
      strcmp(p->tools[p->cur].ref, ref) == 0 &&
      !p->tools[p->cur].enabled)
    chat_systemf(&a->chat, "tool %s held disabled by pinning %s "
                 "approve its lockfile entry first", ref,
                 a->theme.bullet);
  refresh_stats(a);
}

static void cmd_export(tui_app *a) {
  char *text = NULL;
  if (busy_guard(a)) return;
  if (asngn_session_export(a->ses, &text) == ASNGN_OK) {
    chat_systemf(&a->chat,
                 "report written: sessions/%s/report.txt (+ report.xcdn)",
                 a->slug);
    if (text != NULL) {
      /* show the first few lines */
      const char *p = text;
      int lines = 0;
      const char *end = text + strlen(text);
      while (p < end && lines < 6) {
        const char *nl = strchr(p, '\n');
        size_t len = nl != NULL ? (size_t)(nl - p) : strlen(p);
        if (len > 0) chat_systemf(&a->chat, "%.*s", (int)len, p);
        lines++;
        if (nl == NULL) break;
        p = nl + 1;
      }
    }
    asngn_free(text);
  } else {
    chat_systemf(&a->chat, "export failed: %s",
                 asngn_last_error(a->ctx));
  }
}

static void do_compact(tui_app *a) {
  if (busy_guard(a)) return;
  if (asngn_session_compact(a->ses) == ASNGN_OK) {
    refresh_stats(a);
    chat_systemf(&a->chat, "session folded and compacted");
  } else {
    chat_systemf(&a->chat, "compact failed: %s", asngn_last_error(a->ctx));
  }
}

static void do_pin(tui_app *a, size_t turn) {
  if (turn == 0) chat_systemf(&a->chat, "nothing to pin yet");
  else if (asngn_session_pin(a->ses, turn, 1) == ASNGN_OK)
    chat_systemf(&a->chat, "pinned turn %zu", turn);
  else chat_systemf(&a->chat, "pin failed: %s", asngn_last_error(a->ctx));
}

/* ── the prompt ───────────────────────────────────────────────────────── */

static void submit_editor(tui_app *a) {
  char text[TUI_ED_MAX];
  int cx, cy;
  if (a->ed.len == 0) return;
  memcpy(text, a->ed.buf, a->ed.len);
  text[a->ed.len] = '\0';
  ed_hist_add(&a->ed, text);
  ed_clear(&a->ed);
  a->chat.scroll = 0; /* sending returns to the tail */
  a->chat.unseen = 0;

  /* Paint the cleared editor before command handling or asngn_submit:
   * submission may wait for a session fold, and the old prompt must not
   * remain visible during that wait. Cached stats are sufficient for
   * this immediate input-only frame; the regular structural repaint
   * refreshes them immediately afterwards. */
  a->dirty = a->structural = 1;
  tui_render_frame(a, &a->term.cur, &cx, &cy);
  tui_term_render(&a->term, cx, cy);
  a->last_render_ms = now_ms();
  a->dirty = a->structural = 0;

  if (a->task != NULL) {
    if (a->pending_n < TUI_PENDING_MAX) {
      char *dup = malloc(strlen(text) + 1);
      if (dup != NULL) {
        strcpy(dup, text);
        a->pending[a->pending_n++] = dup;
        chat_systemf(&a->chat, "queued (%zu waiting)", a->pending_n);
      }
    } else {
      chat_systemf(&a->chat, "queue full %s wait for the turn",
                   a->theme.bullet);
    }
    return;
  }
  start_turn(a, text);
}

static void rate_last(tui_app *a, int signal) {
  if (a->last_turn == 0) {
    chat_systemf(&a->chat, "no answer to rate yet");
    return;
  }
  if (asngn_feedback(a->ses, a->last_turn, signal) == ASNGN_OK)
    chat_systemf(&a->chat, "rated %s (turn %zu)",
                 signal > 0 ? a->theme.check : a->theme.cross,
                 a->last_turn);
  else
    chat_systemf(&a->chat, "feedback failed: %s",
                 asngn_last_error(a->ctx));
}

static void cancel_running_turn(tui_app *a) {
  if (a->task == NULL) return;
  asngn_task_cancel(a->task);
  snprintf(a->now_what, sizeof a->now_what, "cancelling");
  a->now_t0_ms = now_ms();
  a->structural = 1;
}

/* ── actions: what the menu, the sidebar and the keys run ─────────────── */

int tui_action_state(tui_app *a, tui_action id, char *desc, size_t n) {
  char none[1];
  int busy = a->task != NULL, on = 1;
  const char *text = "";
  char buf[200];
  if (desc == NULL) {
    desc = none;
    n = sizeof none;
  }
  buf[0] = '\0';
  switch (id) {
  case ACT_SESSION_NEW:
    on = !busy;
    if (a->project[0] != '\0')
      snprintf(buf, sizeof buf, "A new session in project %s, working in its folder.", a->project);
    else text = "A new chat: the session on screen has no project.";
    break;
  case ACT_CHAT_NEW:
    on = !busy;
    text = "A new session outside any project: no folder, just a conversation.";
    break;
  case ACT_SIDEBAR:
    text = a->nav.on && a->nav.focus ? "Hide the list of projects and sessions."
                                     : "Go to the list of projects and sessions.";
    break;
  case ACT_EXPORT:
    on = !busy;
    text = "Write this session as a report, next to its data.";
    break;
  case ACT_COMPACT:
    on = !busy;
    text = "Fold the older part of this conversation into memory.";
    break;
  case ACT_SESSION_DELETE:
    on = !busy;
    snprintf(buf, sizeof buf, "Delete session %s and its conversation. It asks first.", a->slug);
    break;
  case ACT_PROJECT_NEW:
    on = !busy;
    text = "A new project: a folder, and its first session.";
    break;
  case ACT_PROJECT_OPEN:
    text = "Pick a project in the sidebar.";
    break;
  case ACT_PROJECT_REMOVE:
    if (a->project[0] == '\0') {
      snprintf(desc, n, "This session is a chat: it has no project.");
      return 0;
    }
    if (a->project_dir[0] == '\0') {
      snprintf(desc, n, "Project %s is not in the list of projects.", a->project);
      return 0;
    }
    on = !busy;
    snprintf(buf, sizeof buf, "Take project %s off the list. Its folder stays. It asks first.",
             a->project);
    break;
  case ACT_MORE:
    if (a->ses) {
      os_rwlock_rdlock(&a->ses->lock);
      on = a->ses->last_capped && a->ses->last_answer && a->ses->last_user_msg;
      os_rwlock_rdunlock(&a->ses->lock);
    } else {
      on = 0;
    }
    if (!on) {
      snprintf(desc, n, "Press Esc and type a message to continue this session.");
      return 0;
    }
    on = !busy;
    text = "Extend the answer that reached its token limit.";
    break;
  case ACT_RETRY:
  case ACT_RATE_GOOD:
  case ACT_RATE_POOR:
  case ACT_PIN:
    if (a->last_turn == 0) {
      snprintf(desc, n, "There is no answer yet.");
      return 0;
    }
    on = !busy || id == ACT_RATE_GOOD || id == ACT_RATE_POOR || id == ACT_PIN;
    text = id == ACT_RETRY ? "Answer the last message again with a stronger model."
           : id == ACT_PIN   ? "Keep the last answer in the model's view for good."
           : id == ACT_RATE_GOOD ? "Tell the agent the last answer was good."
                                 : "Tell the agent the last answer was poor.";
    break;
  case ACT_INSPECTOR:
    text = a->sidebar_on ? "Hide the panel on the right."
                         : "Show what the agent is doing, on the right.";
    break;
  case ACT_HELP:
    text = "The keys of the prompt and the slash commands.";
    break;
  case ACT_SETTINGS:
    text = "Mode, safety, answer length, what is on screen.";
    break;
  case ACT_TOOLS:
    if (!a->mod_ok || !a->mods.astools_ok) {
      snprintf(desc, n, "Tools are switched off in config.xcdn.");
      return 0;
    }
    text = "Switch single tools on and off.";
    break;
  case ACT_MEMORY_ASK:
    if (!a->mod_ok || !a->mods.asper_ok) {
      snprintf(desc, n, "Memory is switched off in config.xcdn.");
      return 0;
    }
    text = "Ask what is remembered, without starting a turn.";
    break;
  case ACT_CACHE_CLEAR:
    text = "Drop the answers kept for reuse, of every session.";
    break;
  case ACT_QUIT:
    text = "Leave asterism. Sessions are kept.";
    break;
  default:
    break;
  }
  snprintf(desc, n, "%s", on ? (buf[0] != '\0' ? buf : text) : BUSY_WHY);
  return on;
}

void tui_action_run(tui_app *a, tui_action id) {
  a->dirty = a->structural = 1;
  switch (id) {
  case ACT_SESSION_NEW: form_open(a, FORM_SESSION_NEW, a->project); break;
  case ACT_CHAT_NEW: form_open(a, FORM_SESSION_NEW, ""); break;
  case ACT_SIDEBAR: tui_sidebar_toggle(a); break;
  case ACT_EXPORT: cmd_export(a); break;
  case ACT_COMPACT: do_compact(a); break;
  case ACT_SESSION_DELETE: form_open(a, FORM_SESSION_DELETE, a->slug); break;
  case ACT_PROJECT_NEW: form_open(a, FORM_PROJECT_NEW, ""); break;
  case ACT_PROJECT_OPEN:
    sidebar_focus(a);
    nav_select(a, NAV_PROJECTS, NULL);
    nav_select(a, NAV_PROJECT, NULL);
    break;
  case ACT_PROJECT_REMOVE: form_open(a, FORM_PROJECT_REMOVE, a->project); break;
  case ACT_MORE: start_continuation(a, 0); break;
  case ACT_RETRY: start_continuation(a, 1); break;
  case ACT_RATE_GOOD: rate_last(a, 1); break;
  case ACT_RATE_POOR: rate_last(a, -1); break;
  case ACT_PIN: do_pin(a, a->last_turn); break;
  case ACT_INSPECTOR:
    a->sidebar_on = !a->sidebar_on;
    a->prefs_dirty = 1;
    break;
  case ACT_HELP: a->help_on = 1; break;
  case ACT_SETTINGS:
    memset(&a->settings, 0, sizeof a->settings);
    a->settings.active = 1;
    break;
  case ACT_TOOLS: perms_open(a); break;
  case ACT_MEMORY_ASK: form_open(a, FORM_MEMORY_ASK, ""); break;
  case ACT_CACHE_CLEAR: form_open(a, FORM_CACHE_CLEAR, ""); break;
  case ACT_QUIT: a->quit = 1; break;
  default: break;
  }
}

int tui_form_submit(tui_app *a) {
  tui_form *m = &a->form;
  m->err[0] = '\0';
  switch (m->kind) {
  case FORM_SESSION_NEW:
    return tui_session_create(a, m->val[0], m->arg, m->err, sizeof m->err);
  case FORM_PROJECT_NEW:
    return tui_project_create(a, m->val[0], m->val[1], m->err, sizeof m->err);
  case FORM_SESSION_DELETE:
    return tui_session_delete(a, m->arg, m->err, sizeof m->err);
  case FORM_PROJECT_REMOVE:
    return tui_project_remove(a, m->arg, m->err, sizeof m->err);
  case FORM_MEMORY_ASK: {
    char *out = NULL;
    chat_entry *e;
    if (m->val[0][0] == '\0') return fail(m->err, sizeof m->err, "Write a question first.");
    if (asngn_recall(a->ctx, m->val[0], &out) != ASNGN_OK)
      return fail(m->err, sizeof m->err, "%s", asngn_last_error(a->ctx));
    chat_systemf(&a->chat, "memory %s %s", a->theme.bullet, m->val[0]);
    e = chat_push(&a->chat, CHAT_SYSTEM);
    if (e != NULL && out != NULL) chat_append(&a->chat, e, out, strlen(out));
    asngn_free(out);
    return 0;
  }
  case FORM_CACHE_CLEAR:
    if (asngn_cache_clear(a->ctx, NULL) != ASNGN_OK)
      return fail(m->err, sizeof m->err, "%s", asngn_last_error(a->ctx));
    refresh_stats(a);
    chat_systemf(&a->chat, "cached answers forgotten");
    return 0;
  default:
    return 0;
  }
}

/* ── what the user chose on screen, kept for the next run ─────────────── */

/* <root>/tui.xcdn holds the choices made in the settings window and with
 * the keys: it is written only after one of them changed, and what it
 * holds wins over the tui section of config.xcdn. */

static const char *const DETAIL_NAMES[4] = {"auto", "terse", "normal", "rich"};

void tui_theme_set(tui_app *a, int plain) {
  if (!a->utf8) plain = 1; /* the terminal cannot show the other one */
  if (plain == a->theme_plain) return;
  a->theme_plain = plain;
  tui_theme_init(&a->theme, plain);
  if (a->term.raw_active) tui_term_invalidate(&a->term);
  a->prefs_dirty = 1;
  a->dirty = a->structural = 1;
}

const char *tui_confirm_mode_name(tui_app *a) {
  asngn_confirm_mode m = a->ctx != NULL ? a->ctx->cfg.autoconfirm : ASNGN_CONFIRM_PROMPT;
  return m == ASNGN_CONFIRM_DENY ? "refuse everything"
         : m == ASNGN_CONFIRM_ALLOW ? "allow everything" : "ask me";
}

void tui_confirm_mode_step(tui_app *a, int dir) {
  static const asngn_confirm_mode ORDER[3] = {ASNGN_CONFIRM_PROMPT, ASNGN_CONFIRM_DENY,
                                              ASNGN_CONFIRM_ALLOW};
  int i = 0;
  if (a->ctx == NULL) return;
  while (i < 2 && ORDER[i] != a->ctx->cfg.autoconfirm) i++;
  a->ctx->cfg.autoconfirm = ORDER[(i + dir + 3) % 3]; /* see the exception note */
}

static void prefs_load(tui_app *a) {
  char *path = os_path_join(a->ctx->root, "tui.xcdn");
  struct xcdn_document *doc = NULL;
  if (path != NULL && asngn_stream_load(a->ctx, path, "tui settings", &doc) == ASNGN_OK &&
      doc != NULL) {
    xcdn_document_t *d = (xcdn_document_t *)doc;
    if (d->values_len > 0) {
      const xcdn_value_t *o = d->values[0]->value;
      const char *s;
      bool b;
      int i;
      if (asngn_xbool(asngn_xfield(o, "sessions"), &b)) a->nav.on = b;
      if ((s = asngn_xstr(asngn_xfield(o, "inspector"))) != NULL) {
        a->sidebar_on = strcmp(s, "off") != 0;
        for (i = 0; i < PANE_COUNT; i++)
          if (strcmp(s, TUI_PANE_NAME[i]) == 0) a->pane = i;
      }
      if ((s = asngn_xstr(asngn_xfield(o, "theme"))) != NULL)
        a->theme_plain = strcmp(s, "plain") == 0;
      if ((s = asngn_xstr(asngn_xfield(o, "detail"))) != NULL)
        for (i = 0; i < 4; i++)
          if (strcmp(s, DETAIL_NAMES[i]) == 0) a->detail = (asngn_detail)i;
    }
    xcdn_document_free(d);
  }
  free(path);
}

static void prefs_save(tui_app *a) {
  xcdn_value_t *obj = xcdn_value_object();
  xcdn_node_t *node = NULL;
  core_buf buf;
  char *path = os_path_join(a->ctx->root, "tui.xcdn");
  bool ok = obj != NULL && path != NULL;
  core_buf_init(&buf);
  ok = ok && asngn_xobj_put(obj, "sessions", xcdn_value_bool(a->nav.on != 0));
  ok = ok && asngn_xobj_put(obj, "inspector",
                            xcdn_value_string(a->sidebar_on ? TUI_PANE_NAME[a->pane] : "off"));
  ok = ok && asngn_xobj_put(obj, "theme",
                            xcdn_value_string(a->theme_plain ? "plain" : "asterism"));
  ok = ok && asngn_xobj_put(obj, "detail", xcdn_value_string(DETAIL_NAMES[a->detail]));
  if (ok && (node = xcdn_node_new(obj)) != NULL) {
    obj = NULL;
    if (asngn_xnode_tag(node, "asngn_tui") &&
        asngn_xnode_write(node, true, &buf) == ASNGN_OK &&
        asngn_buf_appendc(&buf, '\n') == ASNGN_OK)
      (void)asngn_write_atomic(a->ctx, path, buf.data, buf.len);
  }
  if (node != NULL) xcdn_node_free(node);
  if (obj != NULL) xcdn_value_free(obj);
  core_buf_free(&buf);
  free(path);
}

/* ── key handling ─────────────────────────────────────────────────────── */

static void handle_key(tui_app *a, const tui_key *k) {
  a->dirty = 1;

  if (a->confirm.active) { tui_confirm_key(a,k); return; }
  if (a->form.kind != FORM_NONE) { form_key(a, k); return; }
  if (a->settings.active) { settings_key(a, k); return; }
  if (a->menu.active) { menu_key(a, k); return; }
  if (a->perms.active) { /* arrows move, Space/Enter toggles, Esc closes */
    switch (k->kind) {
    case TK_UP:
      if (a->perms.cur > 0) a->perms.cur--;
      break;
    case TK_DOWN:
      if (a->perms.cur + 1 < (int)a->perms.n) a->perms.cur++;
      break;
    case TK_HOME:
      a->perms.cur = 0;
      break;
    case TK_END:
      if (a->perms.n > 0) a->perms.cur = (int)a->perms.n - 1;
      break;
    case TK_ENTER:
      perms_toggle(a);
      break;
    case TK_CHAR:
      if (k->utf8[0] == ' ') perms_toggle(a);
      else if (k->utf8[0] == 'q') a->perms.active = 0;
      break;
    case TK_ESC:
    case TK_CTRL_C:
    case TK_CTRL_D:
      a->perms.active = 0;
      break;
    default:
      break;
    }
    a->structural = 1;
    return;
  }
  if (a->help_on) {
    if (k->kind == TK_ESC || k->kind == TK_F1 || k->kind == TK_CTRL_C ||
        k->kind == TK_CTRL_D ||
        (k->kind == TK_CHAR && k->utf8[0] == 'q'))
      a->help_on = 0;
    return;
  }

  /* the two keys to remember: the menu, and the sessions sidebar */
  if (k->kind == TK_CTRL_X) {
    menu_open(a);
    a->structural = 1;
    return;
  }
  if (k->kind == TK_CTRL_B) {
    tui_sidebar_toggle(a);
    return;
  }
  if (a->nav.on && a->nav.focus && k->kind != TK_F1) {
    nav_key(a, k);
    return;
  }

  switch (k->kind) {
  case TK_CHAR:
    ed_insert(&a->ed, k->utf8, strlen(k->utf8));
    break;
  case TK_ENTER:
    submit_editor(a);
    a->structural = 1;
    break;
  case TK_NEWLINE: /* Alt+Enter / Ctrl+J */
    ed_insert(&a->ed, "\n", 1);
    a->structural = 1;
    break;
  case TK_ESC:
    cancel_running_turn(a);
    break;
  case TK_CTRL_C:
    if (a->task != NULL) cancel_running_turn(a);
    else a->quit = 1;
    break;
  case TK_CTRL_D:
    if (a->ed.len == 0) a->quit = 1;
    else ed_delete(&a->ed);
    break;
  case TK_TAB:
    if (!a->sidebar_on) {
      a->sidebar_on = 1;
      a->structural = 1;
    } else if (a->pane + 1 < PANE_COUNT) {
      a->pane++;
      a->structural = 1;
    } else {
      a->pane = PANE_STATS;
      a->sidebar_on = 0; /* past the last one: hide */
      a->structural = 1;
    }
    break;
  case TK_F1: a->help_on = 1; break;
  case TK_F2: case TK_F3: case TK_F4:
    a->pane = k->kind - TK_F2;
    a->sidebar_on = 1;
    a->structural = 1;
    break;
  case TK_F7: rate_last(a, 1); break;
  case TK_F8: rate_last(a, -1); break;
  case TK_PGUP:
    chat_scroll_by(&a->chat,
                   a->chat.last_h > 1 ? a->chat.last_h - 1 : 10);
    a->structural = 1;
    break;
  case TK_PGDN:
    chat_scroll_by(&a->chat,
                   -(a->chat.last_h > 1 ? a->chat.last_h - 1 : 10));
    a->structural = 1;
    break;
  case TK_ALT_UP:
    ed_view_scroll(&a->ed, -1);
    a->structural = 1;
    break;
  case TK_ALT_DOWN:
    ed_view_scroll(&a->ed, 1);
    a->structural = 1;
    break;
  case TK_ALT_PGUP:
    ed_view_scroll(&a->ed,
                   -(a->ed.view_rows > 1 ? a->ed.view_rows - 1 : 1));
    a->structural = 1;
    break;
  case TK_ALT_PGDN:
    ed_view_scroll(&a->ed,
                   a->ed.view_rows > 1 ? a->ed.view_rows - 1 : 1);
    a->structural = 1;
    break;
  case TK_UP:
    if (a->ed.hist_pos >= 0) {
      ed_hist_up(&a->ed);
    } else {
      chat_scroll_by(&a->chat, 1);
      a->structural = 1;
    }
    break;
  case TK_DOWN:
    if (a->ed.hist_pos >= 0) {
      ed_hist_down(&a->ed);
    } else {
      chat_scroll_by(&a->chat, -1);
      a->structural = 1;
    }
    break;
  case TK_LEFT: ed_left(&a->ed); break;
  case TK_RIGHT: ed_right(&a->ed); break;
  case TK_HOME: ed_home(&a->ed); break;
  case TK_END: ed_end(&a->ed); break;
  case TK_BACKSPACE: ed_backspace(&a->ed); break;
  case TK_DELETE: ed_delete(&a->ed); break;
  case TK_CTRL_U: ed_kill_to_start(&a->ed); break;
  case TK_CTRL_K: ed_kill_to_end(&a->ed); break;
  case TK_CTRL_W: ed_kill_word(&a->ed); break;
  case TK_CTRL_Y: ed_yank(&a->ed); break;
  case TK_CTRL_P: ed_hist_up(&a->ed); break;
  case TK_CTRL_N: ed_hist_down(&a->ed); break;
  default: break;
  }
}

/* ── message drain ────────────────────────────────────────────────────── */

static void drain_queue(tui_app *a) {
  tui_msg *m = tui_queue_drain(&a->q);
  while (m != NULL) {
    tui_msg *next = m->next;
    switch (m->kind) {
    case TMSG_STREAM:
      stream_ingest(a, (asngn_stream_kind)m->level, m->text);
      break;
    case TMSG_EVENT:
      tui_events_ingest(a, m->text);
      break;
    default:
      tui_events_log(a, m->level, m->text);
      break;
    }
    free(m);
    m = next;
  }
}

/* ── welcome line ─────────────────────────────────────────────────────── */

static void welcome(tui_app *a) {
  chat_systemf(&a->chat,
               "asterism %s %s per aspera ad astra %s Ctrl+X opens the menu",
               asngn_version(), a->theme.star,
               a->theme.ascii ? "-" : "\xE2\x80\x94");
}

/* ── --frame-dump: golden-frame hook ─────────────────────────────────── */

/* What the inspector shows for a session of a project after a few turns. */
static void frame_dump_inspector(tui_app *a, int pane) {
  static const char *const EVENTS[] = {
      "#asngn_event { kind: \"turn_start\", data: {} }",
      "#asngn_event { kind: \"classify\", data: { class: \"moderate\", source: \"router\" } }",
      "#asngn_event { kind: \"model_call\", data: { task: \"decide\", model: \"main\", tokens_in: 3100, tokens_out: 60, ms: 900 } }",
      "#asngn_event { kind: \"tool_call\", data: { tool: \"fs\", command: \"read\", ok: true, ms: 12 } }",
      "#asngn_event { kind: \"tool_call\", data: { tool: \"shell\", command: \"run\", ok: false, ms: 2400 } }",
      "#asngn_event { kind: \"model_call\", data: { task: \"answer\", model: \"main\", tokens_in: 4200, tokens_out: 236, ms: 5100 } }",
      "#asngn_event { kind: \"turn_end\", data: {} }",
  };
  size_t i;
  a->pane = pane;
  snprintf(a->slug, sizeof a->slug, "fix-login");
  snprintf(a->project, sizeof a->project, "site");
  snprintf(a->project_dir, sizeof a->project_dir, "/srv/code/site");
  a->redact_on = 1;
  a->ws_ok = 1;
  snprintf(a->ws.branch, sizeof a->ws.branch, "main");
  snprintf(a->ws.head, sizeof a->ws.head, "1a2b3c4d5e6f");
  snprintf(a->ws.build_adapter, sizeof a->ws.build_adapter, "npm");
  a->sstats_ok = a->stats_ok = a->mod_ok = a->consumption_ok = 1;
  a->sstats.turns = 12;
  a->sstats.tokens_prompt = 48200;
  a->sstats.tokens_memory = 3100;
  a->sstats.tokens_gen = 6400;
  a->sstats.tokens_saved = 1200;
  a->sstats.spent_tokens = 54600;
  a->sstats.capped = 1;
  a->sstats.created_at = (long long)time(NULL) - 3 * 86400;
  a->sstats.last_turn_at = (long long)time(NULL) - 2 * 3600;
  a->sstats.last_prompt_tokens = 8200;
  a->budget_session = 200000;
  a->warn_at = 0.8;
  a->stats.cache_hits = 3;
  a->stats.cache_adapts = 1;
  a->stats.cache_misses = 12;
  a->consumption.today.charged_tokens = 120000;
  a->consumption.lifetime.charged_tokens = 2400000;
  a->consumption.lifetime.calls = 911;
  a->mods.asper_ok = a->mods.astools_ok = 1;
  a->mods.mem_identity = 12;
  a->mods.mem_context = 40;
  a->mods.mem_project = 7;
  a->mods.mem_deprecated = 3;
  a->mods.mem_last_cycle_at = (long long)time(NULL) - 1800;
  a->mods.tools_total = 7;
  a->mods.tools_enabled = 5;
  a->mods.tools_unavailable = 1;
  a->mods.tool_invocations = 42;
  a->mods.tool_ok = 40;
  a->mods.tool_failed = 1;
  a->mods.tool_denied = 1;
  a->models_n = 2;
  snprintf(a->models[0].id, sizeof a->models[0].id, "main");
  snprintf(a->models[0].file, sizeof a->models[0].file, "qwen3-14b-q4.gguf");
  snprintf(a->models[0].roles, sizeof a->models[0].roles, "router planner generator");
  a->models[0].resident = 1;
  snprintf(a->models[1].id, sizeof a->models[1].id, "embed");
  snprintf(a->models[1].file, sizeof a->models[1].file, "bge-small.gguf");
  a->models[1].embedding = 1;
  for (i = 0; i < sizeof EVENTS / sizeof EVENTS[0]; i++) tui_events_ingest(a, EVENTS[i]);
}

/* 1 idle, 2 confirmation, 3 a turn at work, 4 the menu, 5 the sessions
 * sidebar, 6 settings, 7 a form, 8.. the views of the inspector */
static int run_frame_dump(int mode) {
  int confirmation = mode == 2;
  tui_app a;
  tui_frame f;
  int cx, cy, x, y;
  memset(&a, 0, sizeof a);
  a.live_idx = -1;
  a.think_idx = a.draft_idx = a.tool_idx = -1;
  a.detail = ASNGN_DETAIL_AUTO;
  a.usage_mode = ASNGN_USAGE_CODING;
  a.security_profile = ASNGN_SECURITY_CODING_SANDBOXED;
  a.sidebar_on = 1;
  a.pane = PANE_STATS;
  tui_theme_init(&a.theme, 0); /* golden frames are stable: ⁂ asterism */
  a.utf8 = 1;
  snprintf(a.slug, sizeof a.slug, "main");
  chat_init(&a.chat);
  ed_init(&a.ed);
  tui_queue_init(&a.q, NULL);
  welcome(&a);

  if (confirmation) {
    a.confirm.review = calloc(1,sizeof *a.confirm.review);
    if (!a.confirm.review) return 1;
    core_buf args; core_buf_init(&args);
    for (int i = 0; i < 120; i++)
      if (asngn_buf_printf(&args,"Review line %03d: café 日本語\n",i) != ASNGN_OK) return 1;
    if (asngn_buf_appends(&args,"PAYLOAD_END") != ASNGN_OK) return 1;
    a.confirm.review->arguments = core_buf_detach(&args); core_buf_free(&args);
    snprintf(a.confirm.review->tool_ref,sizeof a.confirm.review->tool_ref,"edit@1.0.0");
    snprintf(a.confirm.review->command,sizeof a.confirm.review->command,"patch");
    a.confirm.active = 1;
  }
  if (mode == 3) { /* a turn at work, as the engine reports it */
    chat_entry *u = chat_push(&a.chat, CHAT_USER);
    if (u != NULL) chat_append(&a.chat, u, "Write a terminal game in C", 26);
    a.task = (asngn_task *)&a; /* only its presence is read while drawing */
    a.sidebar_on = 0;
    stream_ingest(&a, ASNGN_STREAM_THINKING, "A small game. I will plan it first.");
    stream_ingest(&a, ASNGN_STREAM_TOOL_START, "asterism_plan");
    stream_ingest(&a, ASNGN_STREAM_PLAN,
                  "[x] Write the skeleton\n[>] Add input handling\n[ ] Add the game loop\n[ ] Build and run");
    stream_ingest(&a, ASNGN_STREAM_TOOL, "fs.write path=game.c content=(2.1 kB)");
    stream_ingest(&a, ASNGN_STREAM_TOOL_RESULT, "ok: {bytes_written: 2104}");
    stream_ingest(&a, ASNGN_STREAM_THINKING, "Now the keys.");
    stream_ingest(&a, ASNGN_STREAM_TOOL_START, "fs_write");
    stream_ingest(&a, ASNGN_STREAM_TOOL_INPUT,
                  "{\"path\":\"game.c\",\"mode\":\"append\",\"content\":\"static int key(void)\\n{\\n  return getchar();");
    a.act_t0_ms = now_ms();
    a.live_t0_ms = 0;
  }
  if (mode >= 4) { /* a session of a project, and the list it is in */
    static const tui_nav_row ROWS[] = {
        {NAV_CHATS, "CHATS", "", "", 0, 0, 0},
        {NAV_SESSION, "main", "", "2h", 0, 0, 0},
        {NAV_SESSION, "ideas", "", "3d", 0, 0, 0},
        {NAV_PROJECTS, "PROJECTS", "", "", 0, 0, 0},
        {NAV_PROJECT, "site", "", "", 0, 1, 1},
        {NAV_SESSION, "fix-login", "site", "now", 0, 1, 0},
        {NAV_SESSION, "site", "site", "1d", 0, 0, 0},
        {NAV_PROJECT, "game", "", "2", 0, 0, 0},
    };
    snprintf(a.slug, sizeof a.slug, "fix-login");
    snprintf(a.project, sizeof a.project, "site");
    snprintf(a.project_dir, sizeof a.project_dir, "/home/me/code/site");
    a.last_turn = 1;
    a.nav.rows = malloc(sizeof ROWS);
    if (a.nav.rows == NULL) return 1;
    memcpy(a.nav.rows, ROWS, sizeof ROWS);
    a.nav.n = sizeof ROWS / sizeof ROWS[0];
    a.nav.on = 1;
    a.nav.cur = 5;
    if (mode == 4) menu_open(&a);
    if (mode == 5) a.nav.focus = 1;
    if (mode == 6) a.settings.active = 1;
    if (mode == 7) form_open(&a, FORM_PROJECT_NEW, "");
  }
  if (mode >= 8) frame_dump_inspector(&a, mode - 8);
  if (tui_frame_alloc(&f, mode >= 8 ? 112 : 80, mode >= 8 ? 34 : 24) != 0) return 1;
  tui_render_frame(&a, &f, &cx, &cy);
  if (confirmation) {
    tui_key end = {0}; end.kind = TK_END;
    tui_confirm_key(&a,&end);
    tui_render_frame(&a,&f,&cx,&cy);
  }

  for (y = 0; y < f.h; y++) {
    char line[80 * 4 + 1];
    size_t n = 0;
    for (x = 0; x < f.w; x++) {
      const char *g = f.cells[y * f.w + x].utf8;
      size_t l = strlen(g[0] != '\0' ? g : " ");
      if (n + l < sizeof line) {
        memcpy(line + n, g[0] != '\0' ? g : " ", l);
        n += l;
      }
    }
    while (n > 0 && line[n - 1] == ' ') n--; /* trim */
    line[n] = '\0';
    puts(line);
  }
  tui_frame_free(&f);
  chat_free(&a.chat);
  ed_free(&a.ed);
  tui_queue_free(&a.q);
  a.task = NULL;
  free(a.nav.rows);
  tui_confirm_clear(&a);
  return 0;
}

/* ── interactive mode ─────────────────────────────────────────────────── */

/* The session a run starts in. With a project: that project's session of
 * this name, made now when it does not exist yet. With none, a new one is
 * a chat. */
static asngn_err session_start(asngn_ctx *c, const char *session,
                               const char *project, asngn_session **out) {
  char in[65] = "", *dir;
  int exists;
  dir = session != NULL ? os_path_join(c->sessions_dir, session) : NULL;
  exists = dir != NULL && os_is_dir(dir);
  free(dir);
  if (!exists) return asngn_session_create(c, session, project, out);
  if (project == NULL) return asngn_session_open(c, session, out);
  (void)asngn_session_manifest_project(c, session, in);
  if (strcmp(in, project) != 0)
    return asngn_seterr(c, ASNGN_ERR_INVALID,
                        in[0] != '\0' ? "session %s belongs to project %s, not %s"
                                      : "session %s belongs to no project%s, not to %s",
                        session, in, project);
  return asngn_session_open(c, session, out);
}

/* session NULL: the one to open follows from the project, or is "main". */
static int run_interactive(const char *root, const char *config,
                           const char *workspace, int allow_degraded,
                           const char *session, const char *project) {
  asngn_open_params p;
  tui_app a;
  asngn_err e;
  int truecolor_hint = -1;
  char latest[72] = "";

  /* refuse pipes before the engine spins up */
  {
    const char *tm = getenv("TERM");
    if (!asngn_tty_in() || !asngn_tty_out() ||
        (tm != NULL && strcmp(tm, "dumb") == 0)) {
      fprintf(stderr,
              "asterism: the interactive TUI needs a terminal "
              "(TERM=dumb or output is not a tty).\n"
              "       from a program, use: asterism mcp\n");
      return 1;
    }
  }

  memset(&a, 0, sizeof a);
  a.live_idx = -1;
  a.think_idx = a.draft_idx = a.tool_idx = -1;
  a.detail = ASNGN_DETAIL_AUTO;
  a.sidebar_on = 1;
  a.pane = PANE_STATS;
  chat_init(&a.chat);
  ed_init(&a.ed);

  memset(&p, 0, sizeof p);
  p.engine_root = root;
  p.config_path = config;
  p.workspace_root = workspace;
  p.allow_degraded = allow_degraded;
  e = asngn_open(&p, &a.ctx);
  if (e != ASNGN_OK) {
    fprintf(stderr, "asterism: open failed: %s\n", asngn_err_name(e));
    return 1;
  }

  /* INTERNAL-HEADER EXCEPTION (see the file comment): a read-only
   * snapshot of TUI/budget config. */
  a.theme_plain = a.ctx->cfg.theme == ASNGN_THEME_PLAIN;
  if (a.ctx->cfg.truecolor == ASNGN_TRUECOLOR_ON) truecolor_hint = 1;
  if (a.ctx->cfg.truecolor == ASNGN_TRUECOLOR_OFF) truecolor_hint = 0;
  a.budget_session = a.ctx->cfg.session_tokens;
  a.warn_at = a.ctx->cfg.warn_at;
  {
    int i;
    for (i = 0; i < PANE_COUNT; i++)
      if (strcmp(a.ctx->cfg.inspector, TUI_PANE_NAME[i]) == 0) a.pane = i;
  }
  prefs_load(&a);
  a.utf8 = tui_locale_utf8();
  if (!a.utf8) a.theme_plain = 1; /* ASCII fallback */
  tui_theme_init(&a.theme, a.theme_plain);

  /* --project alone opens the project: the session used last in it, or
   * its first one, named after it. */
  if (session == NULL && project != NULL &&
      session_latest(&a, project, NULL, latest, sizeof latest))
    session = latest;
  if (session == NULL)
    session = project != NULL && !session_exists(&a, project) ? project
              : project != NULL ? NULL : "main";
  e = session_start(a.ctx, session, project, &a.ses);
  if (e != ASNGN_OK) {
    fprintf(stderr, "asterism: %s: %s\n", asngn_err_name(e),
            asngn_last_error(a.ctx));
    asngn_close(a.ctx);
    return 1;
  }
  session_snapshot(&a);

  if (tui_term_open(&a.term, truecolor_hint) != 0) {
    asngn_session_close(a.ses);
    asngn_close(a.ctx);
    return 1;
  }
  tui_queue_init(&a.q, &a.term);
  asngn_set_event_sink(a.ctx, cb_event, &a);
  asngn_set_logger(a.ctx, cb_log, &a); /* keep stderr clean in the TUI */

  refresh_stats(&a);
  welcome(&a);
  say_where(&a);
  chat_replay(&a); /* resumed sessions show their full history */
  nav_build(&a);
  nav_select(&a, NAV_SESSION, a.slug);
  a.dirty = a.structural = 1;

  while (!a.quit) {
    long long now = now_ms();
    int sr = 0, wr = 0;

    if (tui_term_quit_requested()) break;

    if (a.task != NULL || a.now_what[0] != '\0') {
      int sp = (int)((now / 90) % a.theme.spinner_n);
      if (sp != a.spin) {
        a.spin = sp;
        a.dirty = 1;
      }
      a.dirty = 1; /* the live-phase elapsed counter ticks */
    }

    /* ~60 fps cap: coalesce token floods into one repaint */
    if (a.dirty &&
        (a.structural || now - a.last_render_ms >= 16)) {
      int cx, cy;
      if (a.structural) refresh_stats(&a);
      tui_render_frame(&a, &a.term.cur, &cx, &cy);
      tui_term_render(&a.term, cx, cy);
      a.last_render_ms = now;
      a.dirty = a.structural = 0;
    }

    {
      int timeout = a.task != NULL || a.confirm.active ||
                            a.now_what[0] != '\0'
                        ? 60
                        : 300;
      if (a.dirty) {
        /* a repaint was deferred by the fps cap above: wake as soon
         * as the 16 ms frame budget elapses, not a full idle sleep */
        long long left = 16 - (now - a.last_render_ms);
        if (left < 1) left = 1;
        if ((long long)timeout > left) timeout = (int)left;
      }
      if (tui_term_poll(&a.term, timeout, &sr, &wr) < 0) break;
    }
    if (wr && tui_term_drain_wake(&a.term)) {
      tui_term_invalidate(&a.term);
      a.dirty = a.structural = 1;
    }
    drain_queue(&a);
    if (sr) {
      tui_key keys[64];
      int nk, i;
      /* drain: bursts (pastes) can exceed 64 keys per call, and the
       * carry buffer may hold a reassembled sequence — loop until the
       * decoder runs dry so no input is dropped */
      do {
        nk = tui_term_read_keys(&a.term, keys, 64);
        for (i = 0; i < nk && !a.quit; i++) handle_key(&a, &keys[i]);
      } while (nk > 0 && !a.quit);
    }
    if (a.term.in_hup) a.quit = 1; /* stdin EOF/hangup: shut down */
    check_task(&a);
    /* messages queued while the engine folded: retry once it settles */
    if (a.task == NULL && a.pending_n > 0 && !a.quit &&
        now_ms() >= a.pending_retry_ms) {
      char *next = a.pending[0];
      memmove(a.pending, a.pending + 1,
              (a.pending_n - 1) * sizeof a.pending[0]);
      a.pending_n--;
      start_turn(&a, next);
      free(next);
    }
  }

  /* clean shutdown: cancel, close, restore (task list) */
  if (a.task != NULL) {
    asngn_turn_result r;
    asngn_task_cancel(a.task);
    if (asngn_task_wait(a.task, 3000, &r) == ASNGN_OK)
      asngn_turn_result_free(&r);
    asngn_task_free(a.task);
    a.task = NULL;
  }
  asngn_set_event_sink(a.ctx, NULL, NULL);
  asngn_set_logger(a.ctx, NULL, NULL);
  asngn_session_close(a.ses);
  if (a.prefs_dirty) prefs_save(&a);
  asngn_close(a.ctx);
  tui_term_close(&a.term);
  tui_queue_free(&a.q);
  {
    size_t i;
    for (i = 0; i < a.pending_n; i++) free(a.pending[i]);
  }
  tui_confirm_clear(&a);
  asngn_free(a.perms.tools);
  free(a.nav.rows);
  chat_free(&a.chat);
  ed_free(&a.ed);
  return 0;
}

/* ── argument parsing ─────────────────────────────────────────────────── */

void asngn_tui_usage(FILE *out) {
  fprintf(out,
          "usage: asterism [--root <dir>] [--config <file>] "
          "[--workspace <dir>]\n"
          "                [--allow-degraded] [--session <name>] "
          "[--project <name>]\n"
          "\n"
          "  --root <dir>       override engine root (default: ~/asterism)\n"
          "  --workspace <dir>  use an external workspace instead of the "
          "session workspace\n"
          "  --session <name>   open that session; a new one is a chat, or "
          "belongs to\n"
          "                     --project\n"
          "  --project <name>   open that project: the session used last "
          "in it, or a\n"
          "                     new one; its sessions work in its folder\n");
}

static const char *arg_value(int argc, char **argv, int *i,
                             const char *name) {
  const char *s = argv[*i];
  size_t n = strlen(name);
  if (strncmp(s, name, n) == 0 && s[n] == '=') return s + n + 1;
  if (strcmp(s, name) == 0 && *i + 1 < argc) {
    (*i)++;
    return argv[*i];
  }
  return NULL;
}

/* The default mode: the interactive TUI. */
int asngn_tui_main(int argc, char **argv) {
  const char *root = NULL;
  const char *config = NULL;
  const char *workspace = NULL;
  const char *session = NULL;
  const char *project = NULL;
  int frame_dump = 0;
  int allow_degraded = 0;
  int i;

  for (i = 1; i < argc; i++) {
    const char *v;
    if ((v = arg_value(argc, argv, &i, "--root")) != NULL) {
      root = v;
    } else if ((v = arg_value(argc, argv, &i, "--config")) != NULL) {
      config = v;
    } else if ((v = arg_value(argc, argv, &i, "--workspace")) != NULL) {
      workspace = v;
    } else if ((v = arg_value(argc, argv, &i, "--session")) != NULL) {
      session = v;
    } else if ((v = arg_value(argc, argv, &i, "--project")) != NULL) {
      project = v;
    } else if (strcmp(argv[i], "--allow-degraded") == 0) {
      allow_degraded = 1;
    } else if (strcmp(argv[i], "--frame-dump") == 0) {
      frame_dump = 1; /* hidden: golden-frame hook */
    } else if (strcmp(argv[i], "--frame-dump-confirm") == 0) {
      frame_dump = 2;
    } else if (strcmp(argv[i], "--frame-dump-live") == 0) {
      frame_dump = 3;
    } else if (strcmp(argv[i], "--frame-dump-menu") == 0) {
      frame_dump = 4;
    } else if (strcmp(argv[i], "--frame-dump-sessions") == 0) {
      frame_dump = 5;
    } else if (strcmp(argv[i], "--frame-dump-settings") == 0) {
      frame_dump = 6;
    } else if (strcmp(argv[i], "--frame-dump-form") == 0) {
      frame_dump = 7;
    } else if (strncmp(argv[i], "--frame-dump-pane-", 18) == 0) {
      int k; /* hidden: --frame-dump-pane-<view> */
      for (k = 0; k < PANE_COUNT; k++)
        if (strcmp(argv[i] + 18, TUI_PANE_NAME[k]) == 0) frame_dump = 8 + k;
    } else if (strcmp(argv[i], "--help") == 0) {
      asngn_tui_usage(stdout);
      return 0;
    } else {
      fprintf(stderr, "asterism: unknown argument: %s\n", argv[i]);
      asngn_tui_usage(stderr);
      return 2;
    }
  }

  if (frame_dump) return run_frame_dump(frame_dump);
  return run_interactive(root, config, workspace, allow_degraded, session, project);
}
