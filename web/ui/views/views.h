// The HTML of each part of the page. Each function appends to b; what it draws comes from S (app.h).
// Server and user text goes in only through buf_esc, buf_url or md_render.
#ifndef UI_VIEWS_H
#define UI_VIEWS_H

#include "../app.h"

/* side.c */
void view_side(buf *b);       // projects and their sessions
void view_card(buf *b);       // the model card at the bottom of the sidebar
/* frame.c */
void view_chat_title(buf *b);
void view_chat(buf *b);
void view_head(buf *b);
void view_foot(buf *b);       // the folders of the open session
void view_main(buf *b);       // contents of the open tool panel
void view_toasts(buf *b);
void select_mode(buf *b, const char *attrs, const char *cur);     // <select ATTRS> of the permission modes
void select_effort(buf *b, const char *attrs, const char *cur);
const char *mode_label(const char *mode);   // "auto" -> "Ask for commands"
void select_of(buf *b, const char *attrs, const char *const *values, const char *const *labels, int n, const char *cur);
/* thread.c */
void view_hist(buf *b);       // every message of the open session
void view_block(buf *b, int k);   // message k with its wrapper (id "m<k>")
void view_message(buf *b, int k); // message k, inside its wrapper
void tool_card(buf *b, const char *key, const char *name, const char *args, const char *state, const jval *result);
void view_user(buf *b, const jval *m);   // a message of the user: its text and files
/* live.c */
void view_live(buf *b);       // the reply being written, the approval asked, the last error
void view_status(buf *b);     // the "working" line
void view_plan(buf *b);       // the plan of the turn, above the message box
void plan_steps(buf *b, const jval *plan);   // a plan's steps as a list
/* composer.c */
void view_composer(buf *b);
void view_controls(buf *b);
void view_attach(buf *b);
/* search.c */
void view_found(buf *b);      // the results
/* asters.c, settings.c, monitor.c, modal.c */
void view_asters(buf *b);
void view_settings(buf *b);
void view_updates(buf *b);
const jval *inference_choice(const char **engine);
void view_downloads(buf *b);
void view_monitor(buf *b);
void view_api(buf *b);
void view_api_status(buf *b);
void view_explore(buf *b);
void view_candidates(buf *b);
void view_modal(buf *b);
void view_modal_err(buf *b);
/* help.c */
void help_button(buf *b, const char *id);
void help_heading(buf *b, const char *id);
void view_help(buf *b);

#endif
