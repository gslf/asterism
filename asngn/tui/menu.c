/*
 * menu.c — the menu of the ⁂ asngn TUI, opened with Ctrl+X.
 *
 * Everything the terminal can do is listed here, in groups, each entry
 * with one letter. Ctrl+X then the letter runs it at once, so the menu
 * is also the keymap: nothing else has to be remembered. The arrows and
 * Enter work too, and the line at the foot says what the entry under the
 * cursor would do, or why it cannot run now.
 *
 * MIT License — per aspera ad astra.
 */

#include "tui.h"

#include <stdio.h>
#include <string.h>

typedef struct {
  tui_action  id;    /* ACT_NONE: a group heading */
  char        key;
  const char *label; /* a final '~' is drawn as an ellipsis: it asks more */
  const char *also;  /* the key that does it without the menu, or NULL */
  int         col;
} menu_item;

static const menu_item ITEMS[] = {
    {ACT_NONE, 0, "SESSION", NULL, 0},
    {ACT_SESSION_NEW, 'n', "New session", NULL, 0},
    {ACT_CHAT_NEW, 'c', "New chat", NULL, 0},
    {ACT_SIDEBAR, 'b', "Sessions sidebar", "C-b", 0},
    {ACT_EXPORT, 'e', "Export a report", NULL, 0},
    {ACT_COMPACT, 'k', "Compact the history", NULL, 0},
    {ACT_SESSION_DELETE, 'd', "Delete session~", NULL, 0},
    {ACT_NONE, 0, "PROJECT", NULL, 0},
    {ACT_PROJECT_NEW, 'p', "New project~", NULL, 0},
    {ACT_PROJECT_OPEN, 'o', "Open project~", NULL, 0},
    {ACT_PROJECT_REMOVE, 'x', "Remove project~", NULL, 0},
    {ACT_NONE, 0, "ANSWER", NULL, 1},
    {ACT_MORE, 'm', "Extend truncated answer", NULL, 1},
    {ACT_RETRY, 'r', "Retry, stronger model", NULL, 1},
    {ACT_RATE_GOOD, '+', "Rate it good", "F7", 1},
    {ACT_RATE_POOR, '-', "Rate it poor", "F8", 1},
    {ACT_PIN, '.', "Pin it", NULL, 1},
    {ACT_NONE, 0, "ASTERISM", NULL, 1},
    {ACT_SETTINGS, ',', "Settings~", NULL, 1},
    {ACT_TOOLS, 't', "Tools on and off~", NULL, 1},
    {ACT_MEMORY_ASK, 'a', "Ask memory~", NULL, 1},
    {ACT_CACHE_CLEAR, 'f', "Forget cached answers~", NULL, 1},
    {ACT_INSPECTOR, 'i', "Inspector", "Tab", 1},
    {ACT_HELP, 'h', "Keys", "F1", 1},
    {ACT_QUIT, 'q', "Quit", "C-d", 1},
};
#define ITEMS_N ((int)(sizeof ITEMS / sizeof ITEMS[0]))

char tui_key_letter(const tui_key *k) {
  switch (k->kind) {
  case TK_CHAR:
    if (k->utf8[1] != '\0') return 0;
    if (k->utf8[0] >= 'A' && k->utf8[0] <= 'Z') return (char)(k->utf8[0] - 'A' + 'a');
    return k->utf8[0] == '=' ? '+' : k->utf8[0];
  case TK_CTRL: return k->utf8[0];
  case TK_CTRL_B: return 'b';
  case TK_CTRL_K: return 'k';
  case TK_CTRL_N: return 'n';
  case TK_CTRL_P: return 'p';
  case TK_CTRL_U: return 'u';
  case TK_CTRL_W: return 'w';
  case TK_CTRL_Y: return 'y';
  default: return 0;
  }
}

/* Where each entry goes: its column and its row inside the box. One
 * column on a narrow screen. Returns the rows the tallest column needs. */
static int layout(int cols, int row[ITEMS_N], int col[ITEMS_N]) {
  int next[2] = {0, 0}, i;
  for (i = 0; i < ITEMS_N; i++) {
    int c = cols == 2 ? ITEMS[i].col : 0;
    if (ITEMS[i].id == ACT_NONE && next[c] > 0) next[c]++; /* a gap above */
    col[i] = c;
    row[i] = next[c]++;
  }
  return next[0] > next[1] ? next[0] : next[1];
}

static int first_item(void) {
  int i;
  for (i = 0; i < ITEMS_N; i++)
    if (ITEMS[i].id != ACT_NONE) return i;
  return 0;
}

void menu_open(tui_app *a) {
  a->menu.active = 1;
  a->menu.cur = first_item();
  a->menu.top = 0;
}

void menu_draw(tui_app *a, tui_frame *f) {
  const tui_theme *th = &a->theme;
  tui_menu *m = &a->menu;
  int cols = f->w >= 74 ? 2 : 1;
  int row[ITEMS_N], col[ITEMS_N];
  int rows = layout(cols, row, col);
  int bx, by, bw, bh, cw, view, i;
  char desc[160], hint[120];

  if (!modal_box(a, f, cols == 2 ? 70 : 40, rows + 6, "menu", &bx, &by, &bw, &bh))
    return;
  view = bh - 6;
  cw = (bw - 4) / cols;
  if (row[m->cur] < m->top + 1) m->top = row[m->cur] > 0 ? row[m->cur] - 1 : 0;
  if (row[m->cur] >= m->top + view) m->top = row[m->cur] - view + 1;
  if (m->top > rows - view) m->top = rows - view;
  if (m->top < 0) m->top = 0;

  for (i = 0; i < ITEMS_N; i++) {
    const menu_item *it = &ITEMS[i];
    int x = bx + 2 + col[i] * cw;
    int y = by + 2 + row[i] - m->top;
    int sel = i == m->cur;
    if (row[i] < m->top || row[i] >= m->top + view) continue;
    if (it->id == ACT_NONE) {
      d_putn(f, x + 2, y, it->label, cw - 3, TFG_DIM, TBG_DEFAULT, TA_BOLD);
      continue;
    }
    {
      int on = tui_action_state(a, it->id, NULL, 0);
      char key[2] = {it->key, '\0'};
      if (sel) d_put(f, x, y, th->marker, TFG_ACCENT, TBG_DEFAULT, 0);
      d_put(f, x + 2, y, key, on ? TFG_ACCENT : TFG_DIM, TBG_DEFAULT, on ? TA_BOLD : TA_DIM);
      char label[64];
      size_t len = strlen(it->label);
      int more = len > 0 && it->label[len - 1] == '~';
      snprintf(label, sizeof label, "%.*s%s", (int)(len - (size_t)more), it->label,
               more ? th->ellipsis : "");
      d_putn(f, x + 5, y, label, cw - 7, on ? (sel ? TFG_BRIGHT : TFG_DEFAULT) : TFG_DIM,
             TBG_DEFAULT, on ? (sel ? TA_BOLD : 0) : TA_DIM);
      if (it->also != NULL)
        d_put(f, x + cw - 2 - (int)strlen(it->also), y, it->also, TFG_DIM, TBG_DEFAULT, TA_DIM);
    }
  }

  desc[0] = '\0';
  {
    int on = tui_action_state(a, ITEMS[m->cur].id, desc, sizeof desc);
    d_putn(f, bx + 2, by + bh - 3, desc, bw - 4, on ? TFG_DEFAULT : TFG_AMBER, TBG_DEFAULT, 0);
  }
  snprintf(hint, sizeof hint, "a letter runs it %s arrows and Enter too %s Esc closes",
           th->bullet, th->bullet);
  d_putn(f, bx + 2, by + bh - 2, hint, bw - 4, TFG_DIM, TBG_DEFAULT, TA_DIM);
}

static void run(tui_app *a, int i) {
  a->menu.cur = i; /* a refusal is explained on that entry's line */
  if (!tui_action_state(a, ITEMS[i].id, NULL, 0)) return;
  a->menu.active = 0;
  tui_action_run(a, ITEMS[i].id);
}

void menu_key(tui_app *a, const tui_key *k) {
  tui_menu *m = &a->menu;
  int cols = a->term.cur.w >= 74 || a->term.cur.w == 0 ? 2 : 1;
  int row[ITEMS_N], col[ITEMS_N];
  int i, step = 0;
  char letter;
  a->structural = 1;
  (void)layout(cols, row, col);

  switch (k->kind) {
  case TK_ESC:
  case TK_CTRL_C:
  case TK_CTRL_D:
  case TK_CTRL_X:
    m->active = 0;
    return;
  case TK_ENTER:
    run(a, m->cur);
    return;
  case TK_UP: step = -1; break;
  case TK_DOWN: step = 1; break;
  case TK_HOME:
    m->cur = first_item();
    return;
  case TK_END:
    m->cur = ITEMS_N - 1;
    return;
  case TK_LEFT:
  case TK_RIGHT: { /* the other column, at the nearest row */
    int want = !col[m->cur], best = -1;
    if (cols < 2) return;
    for (i = 0; i < ITEMS_N; i++) {
      int d, bd;
      if (ITEMS[i].id == ACT_NONE || col[i] != want) continue;
      d = row[i] > row[m->cur] ? row[i] - row[m->cur] : row[m->cur] - row[i];
      bd = best < 0 ? 1 << 20
                    : row[best] > row[m->cur] ? row[best] - row[m->cur] : row[m->cur] - row[best];
      if (d < bd) best = i;
    }
    if (best >= 0) m->cur = best;
    return;
  }
  default:
    break;
  }
  if (step != 0) { /* the entries in reading order, around the ends */
    i = m->cur;
    do {
      i = (i + step + ITEMS_N) % ITEMS_N;
    } while (ITEMS[i].id == ACT_NONE);
    m->cur = i;
    return;
  }
  letter = tui_key_letter(k);
  for (i = 0; letter != 0 && i < ITEMS_N; i++)
    if (ITEMS[i].id != ACT_NONE && ITEMS[i].key == letter) {
      run(a, i);
      return;
    }
}
