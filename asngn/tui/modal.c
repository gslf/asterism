/*
 * modal.c — tool-permissions overlay, help overlay, and the box every
 * overlay of the ⁂ asngn TUI is drawn in.
 *
 * Confirmation review lives in confirmation.c. The help overlay lists the keymap and the
 * slash commands; both render through the same cell-buffer path so
 * frames can be golden-tested.
 *
 * MIT License — per aspera ad astra.
 */

#include "tui.h"

#include <stdio.h>
#include <string.h>

/* ── tool permissions overlay (/perms) ────────────────────────────────── */

void modal_draw_perms(tui_app *a, tui_frame *f) {
  const tui_theme *th = &a->theme;
  tui_perms *p = &a->perms;
  int bw = f->w - 8;
  int bh, bx, by, rows, i;
  char title[64];

  if (bw > 48) bw = 48;
  if (bw < 24) bw = f->w - 2;
  if (bw < 20) return; /* hopeless geometry: keys still work */

  rows = (int)p->n > 0 ? (int)p->n : 1; /* 1: the "no tools" line */
  bh = rows + 4;
  if (bh > f->h - 2) bh = f->h - 2;
  if (bh < 5) bh = 5;
  rows = bh - 4; /* visible list rows */
  bx = (f->w - bw) / 2;
  by = (f->h - bh) / 2;
  if (bx < 0) bx = 0;
  if (by < 0) by = 0;

  /* keep the cursor visible */
  if (p->cur < p->top) p->top = p->cur;
  if (p->cur >= p->top + rows) p->top = p->cur - rows + 1;
  if (p->top < 0) p->top = 0;

  d_dim_rect(f, 0, 0, f->w, f->h);
  {
    int x1, y1;
    for (y1 = by; y1 < by + bh; y1++)
      for (x1 = bx; x1 < bx + bw; x1++)
        d_cell(f, x1, y1, " ", TFG_DEFAULT, TBG_DEFAULT, 0);
  }
  d_box(f, bx, by, bw, bh, th, 0, TFG_DIM, 0);
  snprintf(title, sizeof title, " tools %s ", th->star);
  d_put(f, bx + 2, by, title, TFG_ACCENT, TBG_DEFAULT, TA_BOLD);

  if (p->n == 0) {
    d_putn(f, bx + 2, by + 2, "no tools in the registry", bw - 4,
           TFG_DIM, TBG_DEFAULT, TA_DIM);
  }
  for (i = 0; i < rows && p->top + i < (int)p->n; i++) {
    const asngn_tool_info *t = &p->tools[p->top + i];
    int sel = p->top + i == p->cur;
    int y = by + 2 + i;
    int cx = bx + 2;
    uint8_t fg = t->available ? TFG_DEFAULT : TFG_DIM;
    cx += d_put(f, cx, y, sel ? th->marker : " ", TFG_ACCENT,
                TBG_DEFAULT, 0);
    cx += d_put(f, cx, y, " [", TFG_DIM, TBG_DEFAULT, 0);
    cx += d_put(f, cx, y, t->enabled ? th->check : " ",
                t->enabled ? TFG_ACCENT : TFG_DIM, TBG_DEFAULT, 0);
    cx += d_put(f, cx, y, "] ", TFG_DIM, TBG_DEFAULT, 0);
    cx += d_putn(f, cx, y, t->ref, bw - 4 - 6 - 14, fg, TBG_DEFAULT,
                 sel ? TA_BOLD : 0);
    if (!t->available)
      d_putn(f, bx + bw - 2 - 13, y, "(unavailable)", 13, TFG_AMBER,
             TBG_DEFAULT, 0);
  }
  {
    char keys[80];
    snprintf(keys, sizeof keys, "Space toggle %s Esc close", th->bullet);
    d_putn(f, bx + 2, by + bh - 2, keys, bw - 4, TFG_DIM, TBG_DEFAULT,
           TA_DIM);
  }
}

/* ── the box every overlay sits in ────────────────────────────────────── */

int modal_box(tui_app *a, tui_frame *f, int bw, int bh, const char *title,
              int *bx, int *by, int *w, int *h) {
  const tui_theme *th = &a->theme;
  char head[80];
  int x, y;
  if (bw > f->w - 2) bw = f->w - 2;
  if (bh > f->h - 2) bh = f->h - 2;
  if (bw < 20 || bh < 5) return 0; /* hopeless geometry: keys still work */
  *bx = (f->w - bw) / 2;
  *by = (f->h - bh) / 2;
  *w = bw;
  *h = bh;
  d_dim_rect(f, 0, 0, f->w, f->h);
  for (y = *by; y < *by + bh; y++)
    for (x = *bx; x < *bx + bw; x++)
      d_cell(f, x, y, " ", TFG_DEFAULT, TBG_DEFAULT, 0);
  d_box(f, *bx, *by, bw, bh, th, 0, TFG_DIM, 0);
  snprintf(head, sizeof head, " %s %s ", title, th->star);
  d_putn(f, *bx + 2, *by, head, bw - 4, TFG_ACCENT, TBG_DEFAULT, TA_BOLD);
  return 1;
}

/* ── help overlay (F1) ────────────────────────────────────────────────── */

static const char *const HELP_KEYS[] = {
    "Ctrl+X       the menu: everything is in there",
    "Ctrl+B       sessions sidebar: show, go to it, hide",
    "Enter        send; Alt+Enter / Ctrl+J newline",
    "Esc          cancel the running turn / close",
    "Tab          the inspector and its views",
    "F2 F3 F4     inspector: stats / info / monitor",
    "F7 / F8      rate the last answer good / poor",
    "Up/Down      scroll the chat; PgUp/PgDn a page",
    "Alt+Up/Down  scroll the prompt; Alt+PgUp/PgDn a page",
    "Ctrl+P / N   previous / next input history",
    "Ctrl+U/K/W/Y kill to start / end / word; yank",
    "Ctrl+D       quit (empty prompt)",
};

void modal_draw_help(tui_app *a, tui_frame *f) {
  const tui_theme *th = &a->theme;
  int nk = (int)(sizeof HELP_KEYS / sizeof HELP_KEYS[0]);
  int bw = f->w - 8;
  int bh = nk + 5;
  int bx, by, row, i;
  char title[64];

  if (bw > 56) bw = 56;
  if (bh > f->h - 2) bh = f->h - 2;
  bx = (f->w - bw) / 2;
  by = (f->h - bh) / 2;
  if (bx < 0) bx = 0;
  if (by < 0) by = 0;

  d_dim_rect(f, 0, 0, f->w, f->h);
  {
    int x1, y1;
    for (y1 = by; y1 < by + bh; y1++)
      for (x1 = bx; x1 < bx + bw; x1++)
        d_cell(f, x1, y1, " ", TFG_DEFAULT, TBG_DEFAULT, 0);
  }
  d_box(f, bx, by, bw, bh, th, 0, TFG_DIM, 0);
  snprintf(title, sizeof title, " keys %s ", th->star);
  d_put(f, bx + 2, by, title, TFG_ACCENT, TBG_DEFAULT, TA_BOLD);

  row = by + 2;
  for (i = 0; i < nk && row < by + bh - 2; i++, row++)
    d_putn(f, bx + 2, row, HELP_KEYS[i], bw - 4, TFG_DEFAULT,
           TBG_DEFAULT, 0);
  d_putn(f, bx + 2, by + bh - 2, "Esc closes", bw - 4, TFG_DIM,
         TBG_DEFAULT, TA_DIM);
}
