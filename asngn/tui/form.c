/*
 * form.c — the small windows of the ⁂ asngn TUI that ask for something:
 * a name to type (a new session, a new project) or a yes/no answer before
 * something is deleted.
 *
 * A form stays open until it succeeds or is cancelled: when what was
 * typed is refused, the reason is shown in it and nothing typed is lost.
 * A question that deletes is answered with y; Enter alone does nothing.
 *
 * MIT License — per aspera ad astra.
 */

#include "tui.h"

#include <stdio.h>
#include <string.h>

void form_open(tui_app *a, tui_form_kind kind, const char *arg) {
  tui_form *m = &a->form;
  memset(m, 0, sizeof *m);
  m->kind = kind;
  m->verb = "create";
  snprintf(m->arg, sizeof m->arg, "%s", arg != NULL ? arg : "");
  switch (kind) {
  case FORM_SESSION_NEW:
    m->nfields = 1;
    m->slug[0] = 1;
    snprintf(m->label[0], sizeof m->label[0], "Name");
    snprintf(m->hint[0], sizeof m->hint[0], "leave empty and one is made up");
    if (m->arg[0] != '\0') {
      snprintf(m->title, sizeof m->title, "new session");
      snprintf(m->text[0], sizeof m->text[0], "A session in project %.40s.", m->arg);
      snprintf(m->text[1], sizeof m->text[1], "It works in the project's folder.");
    } else {
      snprintf(m->title, sizeof m->title, "new chat");
      snprintf(m->text[0], sizeof m->text[0], "A session outside any project.");
      snprintf(m->text[1], sizeof m->text[1], "No folder: just a conversation.");
    }
    break;
  case FORM_PROJECT_NEW:
    m->nfields = 2;
    m->slug[0] = 1;
    snprintf(m->title, sizeof m->title, "new project");
    snprintf(m->text[0], sizeof m->text[0], "A project is a folder.");
    snprintf(m->text[1], sizeof m->text[1], "All its sessions work in that folder.");
    snprintf(m->label[0], sizeof m->label[0], "Name");
    snprintf(m->hint[0], sizeof m->hint[0], "letters, digits and -");
    snprintf(m->label[1], sizeof m->label[1], "Folder");
    snprintf(m->hint[1], sizeof m->hint[1], "leave empty for a new folder");
    break;
  case FORM_SESSION_DELETE:
    snprintf(m->title, sizeof m->title, "delete session");
    snprintf(m->text[0], sizeof m->text[0], "Delete session %.64s?", m->arg);
    snprintf(m->text[1], sizeof m->text[1], "Its conversation is lost for good.");
    break;
  case FORM_PROJECT_REMOVE:
    snprintf(m->title, sizeof m->title, "remove project");
    {
      int count = tui_project_session_count(a, m->arg);
      snprintf(m->text[0], sizeof m->text[0], "Remove project %.40s and its %d session%s?",
               m->arg, count, count == 1 ? "" : "s");
    }
    snprintf(m->text[1], sizeof m->text[1], "Its folder and its files stay where they are.");
    break;
  case FORM_MEMORY_ASK:
    m->nfields = 1;
    m->verb = "ask";
    snprintf(m->title, sizeof m->title, "ask memory");
    snprintf(m->text[0], sizeof m->text[0], "Ask what asterism remembers.");
    snprintf(m->text[1], sizeof m->text[1], "The answer comes from its notes, not from a new turn.");
    snprintf(m->label[0], sizeof m->label[0], "Ask");
    snprintf(m->hint[0], sizeof m->hint[0], "for example: where is the NAS?");
    break;
  case FORM_CACHE_CLEAR:
    snprintf(m->title, sizeof m->title, "forget cached answers");
    snprintf(m->text[0], sizeof m->text[0], "Forget the answers kept for reuse?");
    snprintf(m->text[1], sizeof m->text[1], "Of every session. The next answers are written new.");
    break;
  default:
    break;
  }
}

void form_draw(tui_app *a, tui_frame *f, int *cx, int *cy) {
  const tui_theme *th = &a->theme;
  tui_form *m = &a->form;
  int bx, by, bw, bh, y, i;
  char keys[120];
  if (!modal_box(a, f, 58, 8 + m->nfields + (m->nfields > 0), m->title, &bx, &by, &bw, &bh))
    return;
  y = by + 2;
  d_putn(f, bx + 2, y++, m->text[0], bw - 4, TFG_DEFAULT, TBG_DEFAULT, 0);
  d_putn(f, bx + 2, y++, m->text[1], bw - 4, TFG_DIM, TBG_DEFAULT, 0);
  if (m->nfields > 0) y++;
  for (i = 0; i < m->nfields; i++, y++) {
    int x = bx + 2, room = bw - 4 - 10;
    int cells = tui_u8_count(m->val[i], strlen(m->val[i]));
    const char *shown = m->val[i];
    d_put(f, x, y, i == m->cur ? th->marker : " ", TFG_ACCENT, TBG_DEFAULT, 0);
    d_putn(f, x + 2, y, m->label[i], 7, i == m->cur ? TFG_BRIGHT : TFG_DIM, TBG_DEFAULT, 0);
    x += 10;
    while (cells > room - 1) { /* a long value shows its end */
      shown += tui_u8_next(shown, 0);
      cells--;
    }
    if (m->val[i][0] == '\0')
      d_putn(f, x, y, m->hint[i], room, TFG_DIM, TBG_DEFAULT, TA_DIM);
    else
      d_putn(f, x, y, shown, room, TFG_DEFAULT, TBG_DEFAULT, 0);
    if (i == m->cur) {
      *cx = x + cells;
      *cy = y;
    }
  }
  d_putn(f, bx + 2, by + bh - 3, m->err, bw - 4, TFG_AMBER, TBG_DEFAULT, 0);
  if (m->nfields == 0)
    snprintf(keys, sizeof keys, "y yes %s n or Esc no", th->bullet);
  else if (m->nfields == 1)
    snprintf(keys, sizeof keys, "Enter %s %s Esc cancel", m->verb, th->bullet);
  else
    snprintf(keys, sizeof keys, "Enter %s %s Tab next field %s Esc cancel", m->verb,
             th->bullet, th->bullet);
  d_putn(f, bx + 2, by + bh - 2, keys, bw - 4, TFG_DIM, TBG_DEFAULT, TA_DIM);
}

/* A name takes a-z 0-9 and -; capitals, spaces and _ are turned into
 * that as they are typed, so a name is never refused for its spelling. */
static void type(tui_form *m, const char *utf8) {
  char *v = m->val[m->cur];
  size_t len = strlen(v), n = strlen(utf8);
  char one[2] = {0, 0};
  if (m->slug[m->cur]) {
    char ch = utf8[0];
    if (utf8[1] != '\0') return;
    if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
    if (ch == ' ' || ch == '_') ch = '-';
    if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || (ch == '-' && len > 0)))
      return;
    if (len >= 40) return;
    one[0] = ch;
    utf8 = one;
    n = 1;
  }
  if (len + n >= sizeof m->val[0]) return;
  memcpy(v + len, utf8, n + 1);
}

void form_key(tui_app *a, const tui_key *k) {
  tui_form *m = &a->form;
  a->structural = 1;
  if (k->kind == TK_ESC || k->kind == TK_CTRL_C) {
    m->kind = FORM_NONE;
    return;
  }
  if (m->nfields == 0) {
    char ch = k->kind == TK_CHAR ? k->utf8[0] : '\0';
    if (ch == 'n' || ch == 'N') m->kind = FORM_NONE;
    else if ((ch == 'y' || ch == 'Y') && tui_form_submit(a) == 0) m->kind = FORM_NONE;
    return;
  }
  m->err[0] = '\0';
  switch (k->kind) {
  case TK_CHAR:
    type(m, k->utf8);
    break;
  case TK_BACKSPACE: {
    char *v = m->val[m->cur];
    size_t len = strlen(v);
    if (len > 0) v[tui_u8_prev(v, len)] = '\0';
    break;
  }
  case TK_CTRL_U:
    m->val[m->cur][0] = '\0';
    break;
  case TK_TAB:
  case TK_DOWN:
    m->cur = (m->cur + 1) % m->nfields;
    break;
  case TK_UP:
    m->cur = (m->cur + m->nfields - 1) % m->nfields;
    break;
  case TK_ENTER:
    if (tui_form_submit(a) == 0) m->kind = FORM_NONE;
    break;
  default:
    break;
  }
}
