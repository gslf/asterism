/*
 * settings.c — the settings window of the ⁂ asngn TUI.
 *
 * One row per setting, in three groups that say where the choice is kept:
 * with the session, for this run only, or for the next runs too. Left and
 * Right change the value under the cursor and it applies at once; there is
 * nothing to confirm. The line at the foot explains the value in use.
 *
 * MIT License — per aspera ad astra.
 */

#include "tui.h"

#include <stdio.h>
#include <string.h>

enum {
  SET_MODE = 0, SET_PROFILE, SET_REDACT, SET_CONFIRM,
  SET_DETAIL,
  SET_SIDEBAR, SET_INSPECTOR, SET_THEME,
  SET_N
};

static const char *const LABEL[SET_N] = {
    "Mode", "Safety profile", "Hide secrets", "Permissions",
    "Answer length",
    "Sessions sidebar", "Inspector", "Look",
};

/* The heading drawn above a row, or NULL. */
static const char *heading(int id) {
  switch (id) {
  case SET_MODE: return "THIS SESSION";
  case SET_DETAIL: return "THIS RUN";
  case SET_SIDEBAR: return "SCREEN, REMEMBERED";
  default: return NULL;
  }
}


static const char *detail_name(asngn_detail d) {
  return d == ASNGN_DETAIL_TERSE ? "short" : d == ASNGN_DETAIL_NORMAL ? "normal"
         : d == ASNGN_DETAIL_RICH ? "long" : "automatic";
}

static const char *value(tui_app *a, int id) {
  switch (id) {
  case SET_MODE: return asngn_usage_mode_name(a->usage_mode);
  case SET_PROFILE: return asngn_security_profile_name(a->security_profile);
  case SET_REDACT: return a->redact_on ? "on" : "off";
  case SET_DETAIL: return detail_name(a->detail);
  case SET_CONFIRM: return tui_confirm_mode_name(a);
  case SET_SIDEBAR: return a->nav.on ? "shown" : "hidden";
  case SET_INSPECTOR: return a->sidebar_on ? TUI_PANE_NAME[a->pane] : "hidden";
  default: return a->theme_plain ? "plain" : "asterism";
  }
}

static const char *about(tui_app *a, int id) {
  switch (id) {
  case SET_MODE:
    return a->usage_mode == ASNGN_USAGE_CHAT ? "It only talks: no work on files."
           : a->usage_mode == ASNGN_USAGE_CODING ? "It reads and changes files in the session's folder."
                                                 : "It carries out tasks on its own, step by step.";
  case SET_PROFILE:
    return a->security_profile == ASNGN_SECURITY_CHAT ? "No tools that change anything."
           : a->security_profile == ASNGN_SECURITY_CODING_READONLY ? "It may read files, never change them."
           : a->security_profile == ASNGN_SECURITY_CODING_SANDBOXED
                 ? "It may change files, only inside the folder."
                 : "For runs on its own: it asks only before it destroys something.";
  case SET_REDACT:
    return a->redact_on ? "Passwords and keys are hidden from the model."
                        : "The model sees the text as it is.";
  case SET_DETAIL:
    return a->detail == ASNGN_DETAIL_AUTO ? "The agent picks the length that fits the question."
                                          : "Every answer aims for this length.";
  case SET_CONFIRM: {
    asngn_permission mode = asngn_session_permission(a->ses);
    if (mode == ASNGN_PERMISSION_AUTO) return "Ask before overwrites, deletes, commands and network access.";
    if (mode == ASNGN_PERMISSION_ALLOW) return "Run permitted tools without asking in this session.";
    return "Ask before every tool, including reads.";
  }
  case SET_SIDEBAR: return "Projects and sessions, on the left. Ctrl+B.";
  case SET_INSPECTOR: return "Numbers, models and settings, tools and memory. Tab.";
  default:
    return a->utf8 ? "plain: no colors and no special characters."
                   : "This terminal is not UTF-8: only plain works.";
  }
}

void settings_draw(tui_app *a, tui_frame *f) {
  const tui_theme *th = &a->theme;
  tui_settings *m = &a->settings;
  int bx, by, bw, bh, y, i;
  char keys[120];
  if (!modal_box(a, f, 62, SET_N + 3 * 2 + 5, "settings", &bx, &by, &bw, &bh)) return;
  y = by + 1;
  for (i = 0; i < SET_N && y < by + bh - 4; i++) {
    const char *head = heading(i);
    int sel = i == m->cur, x = bx + 2;
    char val[64];
    if (head != NULL) {
      y++;
      d_putn(f, bx + 4, y++, head, bw - 6, TFG_DIM, TBG_DEFAULT, TA_BOLD);
    }
    if (y >= by + bh - 4) break;
    if (sel) d_put(f, x, y, th->marker, TFG_ACCENT, TBG_DEFAULT, 0);
    d_putn(f, x + 2, y, LABEL[i], 20, sel ? TFG_BRIGHT : TFG_DEFAULT, TBG_DEFAULT,
           sel ? TA_BOLD : 0);
    snprintf(val, sizeof val, sel ? "< %s >" : "  %s", value(a, i));
    d_putn(f, x + 24, y, val, bw - 28, sel ? TFG_ACCENT : TFG_DEFAULT, TBG_DEFAULT, 0);
    y++;
  }
  if (m->note[0] != '\0')
    d_putn(f, bx + 2, by + bh - 3, m->note, bw - 4, TFG_AMBER, TBG_DEFAULT, 0);
  else
    d_putn(f, bx + 2, by + bh - 3, about(a, m->cur), bw - 4, TFG_DEFAULT, TBG_DEFAULT, 0);
  snprintf(keys, sizeof keys, "Up Down choose %s Left Right change %s Esc closes", th->bullet,
           th->bullet);
  d_putn(f, bx + 2, by + bh - 2, keys, bw - 4, TFG_DIM, TBG_DEFAULT, TA_DIM);
}

/* v + dir inside 0..n-1, around the ends */
static int turn(int v, int dir, int n) { return (v + dir + n) % n; }

static void refused(tui_app *a) {
  snprintf(a->settings.note, sizeof a->settings.note, "%s",
           a->task != NULL ? "Not while a turn is running."
                           : asngn_last_error(a->ctx));
}

static void step(tui_app *a, int id, int dir) {
  if (a->ses == NULL) return; /* a frame dump has no engine */
  switch (id) {
  case SET_MODE:
    if (asngn_session_set_mode(a->ses, (asngn_usage_mode)turn((int)a->usage_mode, dir, 3)) !=
        ASNGN_OK)
      refused(a);
    (void)asngn_session_get_mode(a->ses, &a->usage_mode, &a->security_profile);
    break;
  case SET_PROFILE:
    if (asngn_session_set_security_profile(
            a->ses, (asngn_security_profile)turn((int)a->security_profile, dir, 4)) != ASNGN_OK)
      refused(a);
    (void)asngn_session_get_mode(a->ses, &a->usage_mode, &a->security_profile);
    break;
  case SET_REDACT:
    if (asngn_session_redact(a->ses, !a->redact_on) == ASNGN_OK) a->redact_on = !a->redact_on;
    else refused(a);
    break;
  case SET_DETAIL: {
    /* automatic, short, normal, long */
    static const asngn_detail ORDER[4] = {ASNGN_DETAIL_AUTO, ASNGN_DETAIL_TERSE,
                                          ASNGN_DETAIL_NORMAL, ASNGN_DETAIL_RICH};
    int i = 0;
    while (i < 3 && ORDER[i] != a->detail) i++;
    a->detail = ORDER[turn(i, dir, 4)];
    a->prefs_dirty = 1;
    break;
  }
  case SET_CONFIRM:
    if (asngn_session_set_permission(a->ses,
        (asngn_permission)turn(asngn_session_permission(a->ses), dir, 3)) != ASNGN_OK)
      refused(a);
    break;
  case SET_SIDEBAR:
    a->nav.on = !a->nav.on;
    if (a->nav.on) nav_build(a);
    a->prefs_dirty = 1;
    break;
  case SET_INSPECTOR: { /* hidden, then each pane */
    int i = turn(a->sidebar_on ? a->pane + 1 : 0, dir, PANE_COUNT + 1);
    a->sidebar_on = i > 0;
    if (i > 0) a->pane = i - 1;
    a->prefs_dirty = 1;
    break;
  }
  default:
    tui_theme_set(a, !a->theme_plain);
    break;
  }
}

void settings_key(tui_app *a, const tui_key *k) {
  tui_settings *m = &a->settings;
  a->structural = 1;
  m->note[0] = '\0';
  switch (k->kind) {
  case TK_ESC:
  case TK_CTRL_C:
  case TK_CTRL_D:
    m->active = 0;
    break;
  case TK_UP:
  case TK_CTRL_P:
    m->cur = turn(m->cur, -1, SET_N);
    break;
  case TK_DOWN:
  case TK_CTRL_N:
  case TK_TAB:
    m->cur = turn(m->cur, 1, SET_N);
    break;
  case TK_HOME: m->cur = 0; break;
  case TK_END: m->cur = SET_N - 1; break;
  case TK_LEFT: step(a, m->cur, -1); break;
  case TK_RIGHT:
  case TK_ENTER:
    step(a, m->cur, 1);
    break;
  case TK_CHAR:
    if (k->utf8[0] == ' ') step(a, m->cur, 1);
    else if (k->utf8[0] == 'q') m->active = 0;
    break;
  default:
    break;
  }
}
