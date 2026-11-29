/*
 * nav.c — the sessions sidebar of the ⁂ asngn TUI.
 *
 * Two sections: the chats, which belong to no project, and the projects,
 * each with the sessions that work in its folder. The rows are read from
 * disk (the session list, one peek per session, the project list), newest
 * first, so what other frontends of the same root create shows up too.
 *
 * While the sidebar has the keys, the row under the cursor is drawn in
 * reverse and the two lines at the foot say what the keys do there.
 *
 * MIT License — per aspera ad astra.
 */

#include "tui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ── which projects list their sessions ───────────────────────────────── */

static int open_find(const tui_nav *v, const char *project) {
  int i;
  for (i = 0; i < v->open_n; i++)
    if (strcmp(v->open[i], project) == 0) return i;
  return -1;
}

void nav_expand(tui_app *a, const char *project, int on) {
  tui_nav *v = &a->nav;
  int i;
  if (project == NULL || project[0] == '\0') return;
  i = open_find(v, project);
  if (on && i < 0 && v->open_n < TUI_NAV_OPEN_MAX) {
    snprintf(v->open[v->open_n++], sizeof v->open[0], "%s", project);
  } else if (!on && i >= 0) {
    memmove(&v->open[i], &v->open[i + 1],
            (size_t)(v->open_n - i - 1) * sizeof v->open[0]);
    v->open_n--;
  }
}

/* ── rows ─────────────────────────────────────────────────────────────── */

static void age(char *buf, size_t n, long long at, size_t turns) {
  long long mins = ((long long)time(NULL) - at) / 60;
  if (turns == 0) snprintf(buf, n, "new");
  else if (at <= 0 || mins < 1) snprintf(buf, n, "now");
  else if (mins < 60) snprintf(buf, n, "%lldm", mins);
  else if (mins < 60 * 48) snprintf(buf, n, "%lldh", mins / 60);
  else snprintf(buf, n, "%lldd", mins / (60 * 24));
}

/* newest first; names break ties so the order never flickers */
static int by_recent(const void *x, const void *y) {
  const tui_nav_row *a = x, *b = y;
  if (a->at != b->at) return a->at > b->at ? -1 : 1;
  return strcmp(a->name, b->name);
}

static tui_nav_row *row_add(tui_nav_row *rows, size_t *n, int kind,
                            const char *name) {
  tui_nav_row *r = &rows[(*n)++];
  memset(r, 0, sizeof *r);
  r->kind = kind;
  snprintf(r->name, sizeof r->name, "%s", name);
  return r;
}

void nav_select(tui_app *a, int kind, const char *name) {
  tui_nav *v = &a->nav;
  size_t i;
  for (i = 0; i < v->n; i++)
    if (v->rows[i].kind == kind &&
        (name == NULL || strcmp(v->rows[i].name, name) == 0)) {
      v->cur = (int)i;
      return;
    }
}

void nav_build(tui_app *a) {
  tui_nav *v = &a->nav;
  char **slugs = NULL;
  asngn_project_info *ps = NULL;
  tui_nav_row *ses = NULL, *rows = NULL;
  size_t ns = 0, np = 0, n = 0, i, j, chats = 0;
  int keep_kind = -1;
  char keep[72] = "";

  if (a->ctx == NULL) return; /* a frame dump brings its own rows */
  if (v->cur >= 0 && (size_t)v->cur < v->n) {
    keep_kind = v->rows[v->cur].kind;
    snprintf(keep, sizeof keep, "%s", v->rows[v->cur].name);
  }
  if (asngn_session_list(a->ctx, &slugs, &ns) != ASNGN_OK) ns = 0;
  if (asngn_projects_list(a->ctx, &ps, &np) != ASNGN_OK) np = 0;

  ses = calloc(ns + 1, sizeof *ses);
  /* at most: two headings, every session, every project, and one more
   * project per session whose project is not in the list */
  rows = calloc(2 + 2 * ns + np + 1, sizeof *rows);
  if (ses == NULL || rows == NULL) {
    free(ses);
    free(rows);
    asngn_strings_free(slugs, ns);
    asngn_free(ps);
    return;
  }
  for (i = 0; i < ns; i++) {
    tui_nav_row *r = &ses[i];
    asngn_session_peek_info pi;
    size_t turns = 0;
    memset(&pi, 0, sizeof pi);
    r->kind = NAV_SESSION;
    snprintf(r->name, sizeof r->name, "%s", slugs[i]);
    r->current = strcmp(slugs[i], a->slug) == 0;
    if (r->current) {
      /* the open session reads its own live state: a disk peek would
       * race the appenders */
      snprintf(r->project, sizeof r->project, "%s", a->project);
      turns = a->sstats_ok ? a->sstats.turns : 0;
      r->at = (long long)time(NULL);
    } else if (asngn_session_peek(a->ctx, slugs[i], &pi) == ASNGN_OK) {
      snprintf(r->project, sizeof r->project, "%s", pi.project);
      turns = pi.turns;
      r->at = pi.last_turn_at > 0 ? pi.last_turn_at : pi.created_at;
    }
    age(r->meta, sizeof r->meta, r->at, turns);
    if (r->project[0] == '\0') chats++;
  }
  if (ns > 1) qsort(ses, ns, sizeof *ses, by_recent);

  {
    tui_nav_row *h = row_add(rows, &n, NAV_CHATS, "CHATS");
    if (chats == 0) snprintf(h->meta, sizeof h->meta, "none");
  }
  for (i = 0; i < ns; i++)
    if (ses[i].project[0] == '\0') rows[n++] = ses[i];

  {
    tui_nav_row *h = row_add(rows, &n, NAV_PROJECTS, "PROJECTS");
    size_t first = n;
    for (i = 0; i < np; i++) row_add(rows, &n, NAV_PROJECT, ps[i].name);
    if (n == first) snprintf(h->meta, sizeof h->meta, "none");
    /* each project gets its sessions right below it */
    for (j = first; j < n; j++) {
      tui_nav_row *p = &rows[j];
      size_t count = 0, at = j + 1;
      p->current = strcmp(p->name, a->project) == 0;
      p->open = open_find(v, p->name) >= 0;
      for (i = 0; i < ns; i++) {
        if (strcmp(ses[i].project, p->name) != 0) continue;
        count++;
        if (!p->open) continue;
        memmove(&rows[at + 1], &rows[at], (n - at) * sizeof *rows);
        rows[at++] = ses[i];
        n++;
      }
      p = &rows[j]; /* still the same slot: only rows after it moved */
      if (!p->open && count > 0) snprintf(p->meta, sizeof p->meta, "%u", (unsigned)count);
      j = at - 1;
    }
  }

  free(ses);
  asngn_strings_free(slugs, ns);
  asngn_free(ps);
  free(v->rows);
  v->rows = rows;
  v->n = n;
  if (keep_kind >= 0) nav_select(a, keep_kind, keep);
  if (v->cur >= (int)n) v->cur = (int)n - 1;
  if (v->cur < 0) v->cur = 0;
}

/* ── draw ─────────────────────────────────────────────────────────────── */

static void foot(tui_app *a, const tui_nav_row *r, char *l1, char *l2,
                 size_t n) {
  const char *b = a->theme.bullet;
  l1[0] = l2[0] = '\0';
  if (!a->nav.focus) {
    snprintf(l1, n, "C-b here %s C-x menu", b);
    return;
  }
  if (r == NULL) return;
  switch (r->kind) {
  case NAV_CHATS:
    snprintf(l1, n, "Enter new chat");
    break;
  case NAV_PROJECTS:
    snprintf(l1, n, "Enter new project");
    break;
  case NAV_PROJECT:
    snprintf(l1, n, "Enter open %s d remove", b);
    break;
  default:
    snprintf(l1, n, "Enter open %s d delete", b);
    break;
  }
  snprintf(l2, n, "n session %s p project", b);
}

void nav_draw(tui_app *a, tui_frame *f, int x, int y, int w, int h) {
  const tui_theme *th = &a->theme;
  tui_nav *v = &a->nav;
  const tui_nav_row *cur =
      v->cur >= 0 && (size_t)v->cur < v->n ? &v->rows[v->cur] : NULL;
  char l1[64], l2[64];
  int ix = x + 1, iw = w - 2, list_h, feet, i;
  if (w < 16 || h < 6) return;

  d_box(f, x, y, w, h, th, 0, v->focus ? TFG_ACCENT : TFG_DIM, 0);
  d_put(f, x + 1, y, " sessions ", TFG_ACCENT, TBG_DEFAULT,
        v->focus ? TA_BOLD : 0);

  foot(a, cur, l1, l2, sizeof l1);
  feet = l2[0] != '\0' ? 2 : 1;
  list_h = h - 2 - feet;
  if (v->cur < v->top) v->top = v->cur;
  if (v->cur >= v->top + list_h) v->top = v->cur - list_h + 1;
  if (v->top < 0) v->top = 0;

  for (i = 0; i < list_h && v->top + i < (int)v->n; i++) {
    const tui_nav_row *r = &v->rows[v->top + i];
    int ry = y + 1 + i;
    int sel = v->focus && v->top + i == v->cur;
    int cx = ix + 1, room;
    int mlen = tui_u8_count(r->meta, strlen(r->meta));
    uint8_t fg = TFG_DEFAULT, attr = 0;

    if (r->kind == NAV_CHATS || r->kind == NAV_PROJECTS) {
      fg = TFG_DIM;
      attr = TA_BOLD;
    } else if (r->kind == NAV_PROJECT) {
      const char *fold = r->open ? (th->ascii ? "v" : "\xE2\x96\xBE") : th->marker;
      cx += d_put(f, cx, ry, fold, TFG_DIM, TBG_DEFAULT, 0);
      cx += 1;
      if (r->current) fg = TFG_ACCENT;
      attr = TA_BOLD;
    } else {
      if (r->project[0] != '\0') cx += 2; /* under its project */
      if (r->current) {
        d_put(f, cx, ry, th->dot_on, TFG_ACCENT, TBG_DEFAULT, 0);
        fg = TFG_BRIGHT;
      }
      cx += 2;
    }
    room = ix + iw - 1 - cx - (mlen > 0 ? mlen + 1 : 0);
    if (room > 0) d_putn(f, cx, ry, r->name, room, fg, TBG_DEFAULT, attr);
    if (mlen > 0)
      d_put(f, ix + iw - 1 - mlen, ry, r->meta, TFG_DIM, TBG_DEFAULT, 0);
    if (sel) {
      int k;
      for (k = ix; k < ix + iw; k++) {
        tui_cell *c = &f->cells[ry * f->w + k];
        if (c->utf8[0] == '\0') tui_u8_char(c->utf8, " ");
        c->attr |= TA_REVERSE;
      }
    }
  }

  /* the foot: why the last key did nothing, else what the keys do here */
  if (v->note[0] != '\0') {
    size_t cut = 0;
    int cells = 0;
    while (v->note[cut] != '\0' && cells < iw - 2) {
      cut = tui_u8_next(v->note, cut);
      cells++;
    }
    d_putn(f, ix + 1, y + h - 1 - feet, v->note, iw - 2, TFG_AMBER, TBG_DEFAULT, 0);
    if (feet == 2) /* a long reason runs on to the second line */
      d_putn(f, ix + 1, y + h - 2, v->note + cut, iw - 2, TFG_AMBER, TBG_DEFAULT, 0);
  } else {
    d_putn(f, ix + 1, y + h - 1 - feet, l1, iw - 2, TFG_DIM, TBG_DEFAULT, 0);
    if (feet == 2) d_putn(f, ix + 1, y + h - 2, l2, iw - 2, TFG_DIM, TBG_DEFAULT, 0);
  }
}

/* ── keys ─────────────────────────────────────────────────────────────── */

static void note(tui_app *a, const char *err) {
  snprintf(a->nav.note, sizeof a->nav.note, "%s", err);
}

/* The project a new session made from this row belongs to; "" = a chat. */
static const char *row_project(const tui_nav_row *r) {
  if (r == NULL) return "";
  if (r->kind == NAV_PROJECT) return r->name;
  if (r->kind == NAV_SESSION) return r->project;
  return "";
}

void nav_key(tui_app *a, const tui_key *k) {
  tui_nav *v = &a->nav;
  tui_nav_row *r = v->cur >= 0 && (size_t)v->cur < v->n ? &v->rows[v->cur] : NULL;
  char err[160] = "";
  int page = a->chat.last_h > 6 ? a->chat.last_h - 5 : 5;
  char ch = k->kind == TK_CHAR ? k->utf8[0] : '\0';

  v->note[0] = '\0';
  a->structural = 1;
  switch (k->kind) {
  case TK_UP:
  case TK_CTRL_P:
    if (v->cur > 0) v->cur--;
    return;
  case TK_DOWN:
  case TK_CTRL_N:
    if (v->cur + 1 < (int)v->n) v->cur++;
    return;
  case TK_PGUP:
    v->cur = v->cur > page ? v->cur - page : 0;
    return;
  case TK_PGDN:
    v->cur += page;
    if (v->cur >= (int)v->n) v->cur = (int)v->n - 1;
    return;
  case TK_HOME:
    v->cur = 0;
    return;
  case TK_END:
    if (v->n > 0) v->cur = (int)v->n - 1;
    return;
  case TK_ESC:
  case TK_TAB:
  case TK_CTRL_C:
    v->focus = 0; /* back to the prompt; the sidebar stays */
    return;
  case TK_RIGHT:
  case TK_LEFT:
    if (r == NULL) return;
    if (r->kind == NAV_PROJECT) {
      nav_expand(a, r->name, k->kind == TK_RIGHT);
      nav_build(a);
    } else if (r->kind == NAV_SESSION && r->project[0] != '\0' &&
               k->kind == TK_LEFT) {
      nav_select(a, NAV_PROJECT, r->project);
    }
    return;
  case TK_ENTER:
    if (r == NULL) return;
    if (r->kind == NAV_CHATS) {
      form_open(a, FORM_SESSION_NEW, "");
    } else if (r->kind == NAV_PROJECTS) {
      form_open(a, FORM_PROJECT_NEW, "");
    } else if (r->kind == NAV_PROJECT) {
      if (tui_project_open(a, r->name, err, sizeof err) != 0) note(a, err);
    } else if (r->current) {
      v->focus = 0;
    } else if (tui_session_switch(a, r->name, err, sizeof err) != 0) {
      note(a, err);
    }
    return;
  case TK_DELETE:
    ch = 'd';
    break;
  default:
    break;
  }

  switch (ch) {
  case ' ':
    if (r != NULL && r->kind == NAV_PROJECT) {
      nav_expand(a, r->name, !r->open);
      nav_build(a);
    }
    break;
  case 'n':
    form_open(a, FORM_SESSION_NEW, row_project(r));
    break;
  case 'c':
    form_open(a, FORM_SESSION_NEW, "");
    break;
  case 'p':
    form_open(a, FORM_PROJECT_NEW, "");
    break;
  case 'd':
    if (r == NULL) break;
    if (r->kind == NAV_SESSION) form_open(a, FORM_SESSION_DELETE, r->name);
    else if (r->kind == NAV_PROJECT)
      form_open(a, FORM_PROJECT_REMOVE, r->name);
    break;
  default:
    break;
  }
}
