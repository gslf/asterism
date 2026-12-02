/* The plan the model shows the user: a short list of steps and where it is. */
#include "asmodel_json.h"
#include "execution.h"
#include <stdlib.h>
#include <string.h>

static void plan_text(char out[ASNGN_PLAN_TEXT + 1], const char *s) {
  size_t n = 0;
  while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') s++;
  for (; *s && n < ASNGN_PLAN_TEXT; s++) out[n++] = (unsigned char)*s < 0x20 ? ' ' : *s;
  while (n && !core_utf8_valid(out, n)) n--;
  while (n && out[n - 1] == ' ') n--;
  out[n] = 0;
}

asngn_err asngn_plan_text(const asngn_plan *p, core_buf *out) {
  asngn_err e = ASNGN_OK;
  for (size_t i = 0; e == ASNGN_OK && i < p->count; i++)
    e = asngn_buf_printf(out, "%s[%c] %s", i ? "\n" : "",
                         i + 1 < p->current ? 'x' : i + 1 == p->current ? '>' : ' ', p->steps[i]);
  return e;
}

/* The same plan as the model reads it in each request. */
asngn_err asngn_plan_state(const asngn_plan *p, core_buf *out) {
  if (!p->count)
    return asngn_buf_appends(out, "Plan: none. If this needs more than two actions, call "
                                  "asterism_plan before anything else.\n");
  asngn_err e = asngn_buf_appends(out, "Plan shown to the user:");
  for (size_t i = 0; e == ASNGN_OK && i < p->count; i++)
    e = asngn_buf_printf(out, " %zu %s: %s;", i + 1,
                         i + 1 < p->current ? "done" : i + 1 == p->current ? "now" : "to do",
                         p->steps[i]);
  if (e == ASNGN_OK)
    e = asngn_buf_appends(out, p->current > p->count
                                   ? " all steps done.\n"
                                   : " continue the open steps; mark the plan complete when ready to report.\n");
  return e;
}

static void plan_emit(asngn_ctx *c, asngn_turn_state *t) {
  const asngn_plan *p = &t->s->plan;
  core_buf b;
  char data[64];
  core_buf_init(&b);
  if (asngn_plan_text(p, &b) == ASNGN_OK && b.data) asngn_turn_stream_emit(t, ASNGN_STREAM_PLAN, b.data);
  core_buf_free(&b);
  snprintf(data, sizeof data, "{steps: %zu, current: %zu}", p->count, p->current);
  asngn_tele_emit(c, "plan", t->span_root, NULL, t->s->slug, t->led.turn, data);
}

asngn_err asngn_plan_apply(asngn_ctx *c, asngn_turn_state *t, const char *args) {
  asmodel_json_value *obj = NULL;
  asngn_plan next = t->s->plan;
  const char *why = "asterism_plan needs steps (a list of short phrases), current (a number), or both";
  if (asmodel_json_parse(args, strlen(args), &obj) || asmodel_json_typeof(obj) != ASMODEL_JSON_OBJECT)
    goto bad;
  const asmodel_json_value *steps = asmodel_json_object_get(obj, "steps");
  const asmodel_json_value *current = asmodel_json_object_get(obj, "current");
  if (!steps && !current) goto bad;
  if (steps) {
    size_t n = asmodel_json_array_len(steps);
    if (asmodel_json_typeof(steps) != ASMODEL_JSON_ARRAY || !n) goto bad;
    if (n > ASNGN_PLAN_STEPS) {
      why = "asterism_plan takes at most 12 steps: merge the small ones";
      goto bad;
    }
    memset(&next, 0, sizeof next);
    for (size_t i = 0; i < n; i++) {
      const char *s = asmodel_json_string_value(asmodel_json_array_at(steps, i));
      if (!s) goto bad;
      plan_text(next.steps[i], s);
      if (!next.steps[i][0]) goto bad;
    }
    next.count = n;
    next.current = 1;
  }
  if (current) {
    if (!next.count) {
      why = "asterism_plan: there is no plan yet, send steps first";
      goto bad;
    }
    if (!asmodel_json_is_int(current) || asmodel_json_int_value(current) < 1) goto bad;
    long long at = asmodel_json_int_value(current);
    next.current = at > (long long)next.count ? next.count + 1 : (size_t)at;
  }
  asmodel_json_free(obj);
  t->s->plan = next;
  plan_emit(c, t);
  return ASNGN_OK;
bad:
  asmodel_json_free(obj);
  return asngn_seterr(c, ASNGN_ERR_PROTOCOL, "%s", why);
}
