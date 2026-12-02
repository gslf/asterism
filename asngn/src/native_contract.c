/* Provider-safe names and strict engine control arguments; no authority from metadata. */
#include "asmodel_json.h"
#include "native.h"
#include "blob.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

static void control(asngn_native_contract *out, asngn_step_kind kind, const char *name,
                    const char *description, const char *schema) {
  size_t n = out->count++;
  out->schemas[n] = (asmodel_tool_schema){name, description, schema};
  out->kinds[n] = kind;
}

/* Whole-word match of a tool name in the space-separated core list. */
static bool in_core(const char *list, const char *tool) {
  size_t n = strlen(tool);
  for (const char *p = list; (p = strstr(p, tool)) != NULL; p += n)
    if ((p == list || p[-1] == ' ' || p[-1] == ',') && (p[n] == 0 || p[n] == ' ' || p[n] == ','))
      return true;
  return false;
}

asngn_err asngn_native_contract_build(asngn_ctx *c, asngn_turn_state *t, bool call_now,
                                      asngn_native_contract *out) {
  memset(out, 0, sizeof *out);
  size_t n = astools_selection_count(t->tool_selection);
  if (n > 59)
    return asngn_seterr(c, ASNGN_ERR_CONFIG, "native actions: configure tool_limit <= 59");
  /* Functions in name order, not relevance order: the same tools then give
   * the same prompt opening, which inference servers reuse across requests
   * instead of evaluating it again. */
  size_t order[59];
  for (size_t i = 0; i < n; i++) {
    size_t k = i;
    const char *name = astools_selection_get(t->tool_selection, i)->tool;
    while (k && strcmp(astools_selection_get(t->tool_selection, order[k - 1])->tool, name) > 0) {
      order[k] = order[k - 1];
      k--;
    }
    order[k] = i;
  }
  const char *core = c->cfg.astools_core && *c->cfg.astools_core ? c->cfg.astools_core : NULL;
  for (size_t at = 0; call_now && at < n; at++) {
    const astools_selected_command *v = astools_selection_get(t->tool_selection, order[at]);
    if (core && !in_core(core, v->tool)) continue;
    size_t i = out->count;
    uint8_t hash[32];
    char hex[65];
    core_sha256_ctx sha;
    core_sha256_init(&sha);
    core_sha256_update(&sha, v->ref, strlen(v->ref) + 1);
    core_sha256_update(&sha, v->command, strlen(v->command) + 1);
    core_sha256_update(&sha, v->content_sha256, strlen(v->content_sha256));
    core_sha256_final(&sha, hash);
    core_sha256_hex(hash, 32, hex);
    /* Models call tools by readable names: an opaque hash makes them invent
     * one from the description. proc.run becomes proc_run; a name that does
     * not fit, collides, or takes the engine's asterism_ prefix falls back to
     * the hash. The call still binds to the selected command, not the name. */
    size_t len = strlen(v->tool);
    bool readable = len > 0 && len < sizeof out->names[i] && strncmp(v->tool, "asterism", 8);
    for (size_t k = 0; readable && k < len; k++) {
      char ch = v->tool[k];
      out->names[i][k] = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                         (ch >= '0' && ch <= '9') || ch == '-' ? ch : '_';
    }
    if (readable) out->names[i][len] = 0;
    for (size_t j = 0; readable && j < i; j++)
      if (!strcmp(out->names[i], out->names[j])) readable = false;
    if (!readable) snprintf(out->names[i], sizeof out->names[i], "t_%.60s", hex);
    snprintf(out->descriptions[i], sizeof out->descriptions[i], "%s: %.1024s", v->tool, v->summary);
    size_t bytes = strlen(out->descriptions[i]);
    while (bytes && !core_utf8_valid(out->descriptions[i], bytes))
      out->descriptions[i][--bytes] = 0;
    for (size_t j = 0; j < i; j++)
      if (!strcmp(out->names[i], out->names[j])) return ASNGN_ERR_PROTOCOL;
    out->schemas[i] = (asmodel_tool_schema){out->names[i], out->descriptions[i], v->arguments};
    out->commands[i] = v;
    out->kinds[i] = ASNGN_STEP_CALL;
    out->count++;
  }
  /* Tool schemas precede conversation history in the provider's template.
   * Return discovered schemas in the observation, leaving this prefix reusable. */
  if (core && call_now && (out->count < 58 || out->count < n))
    control(out, ASNGN_STEP_CALL, "asterism_use",
            "Run a command returned by asterism_discover using its exact tool name and argument object.",
            "{\"type\":\"object\",\"properties\":{\"tool\":{\"type\":\"string\"},"
            "\"arguments\":{\"type\":\"object\"}},\"required\":[\"tool\",\"arguments\"],"
            "\"additionalProperties\":false}");
  if (out->count > 58)
    return asngn_seterr(c, ASNGN_ERR_CONFIG, "native actions offer %zu tools and reserve six "
                        "control functions of 64: lower tool_limit to 58 or set "
                        "integration.astools.core", out->count);
  if (c->astools_ok && !t->opts.no_tools)
    control(out, ASNGN_STEP_DISCOVER, "asterism_discover",
            "Replace the tool shortlist by name or purpose.",
            "{\"type\":\"object\",\"properties\":{\"input\":{\"type\":\"string\",\"minLength\":1,"
            "\"maxLength\":2048}},\"required\":[\"input\"],\"additionalProperties\":false}");
  if (c->asper_ok)
    control(out, ASNGN_STEP_RECALL, "asterism_recall", "Retrieve memory evidence for a question.",
            "{\"type\":\"object\",\"properties\":{\"input\":{\"type\":\"string\",\"minLength\":1,"
            "\"maxLength\":2048}},\"required\":[\"input\"],\"additionalProperties\":false}");
  /* The control functions are always offered, so the function list (and
   * the prompt opening that holds it) stays the same; asngn_native_steps
   * rejects the ones that do not apply yet, and the model is told why. */
  control(out, ASNGN_STEP_OPEN, "asterism_open",
            "Read a redacted evidence blob at an explicit byte offset.",
            "{\"type\":\"object\",\"properties\":{\"blob\":{\"type\":\"integer\",\"minimum\":1},"
            "\"offset\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":4294967295}},"
            "\"required\":[\"blob\",\"offset\"],\"additionalProperties\":false}");
  control(out, ASNGN_STEP_CLARIFY, "asterism_clarify",
          "Ask the user for missing information needed to proceed.",
          "{\"type\":\"object\",\"properties\":{\"input\":{\"type\":\"string\",\"minLength\":1,"
          "\"maxLength\":2048}},\"required\":[\"input\"],\"additionalProperties\":false}");
  control(out, ASNGN_STEP_PLAN, "asterism_plan",
          "Show the user your plan and where you are. steps: the whole list of short phrases, "
          "sent once (again only to change it). current: the number of the step you are "
          "starting; earlier steps show as done. After the last step set current to the "
          "number of steps plus one.",
          "{\"type\":\"object\",\"properties\":{\"steps\":{\"type\":\"array\",\"items\":"
          "{\"type\":\"string\"},\"minItems\":1,\"maxItems\":12},\"current\":{\"type\":"
          "\"integer\",\"minimum\":1}},\"additionalProperties\":false}");
  control(out, ASNGN_STEP_ANSWER, "asterism_finish",
            "End actions and prepare a response. If the plan cannot proceed, give the concrete blocker.",
            "{\"type\":\"object\",\"properties\":{\"blocked_reason\":{\"type\":\"string\","
            "\"minLength\":1,\"maxLength\":240}},\"additionalProperties\":false}");
  return ASNGN_OK;
}

#define DISCOVERY_MATCHES 3

asngn_err asngn_native_discovery_result(asngn_ctx *c, asngn_turn_state *t) {
  core_buf result = {0};
  asngn_err e = asngn_buf_appends(&result, "Matching tools (registry metadata):\n");
  size_t n = astools_selection_count(t->tool_selection);
  if (!n && e == ASNGN_OK) e = asngn_buf_appends(&result, "No tools available.");
  for (size_t i = 0; e == ASNGN_OK && i < n && i < DISCOVERY_MATCHES; i++) {
    const astools_selected_command *v = astools_selection_get(t->tool_selection, i);
    if (in_core(c->cfg.astools_core, v->tool))
      e = asngn_buf_printf(&result, "%s: already offered directly.\n", v->tool);
    else
      e = asngn_buf_printf(&result, "%s: %s\nasterism_use arguments: %s\n", v->tool, v->summary, v->arguments);
  }
  if (e == ASNGN_OK) e = asngn_work_data(c, t, result.data);
  core_buf_free(&result);
  return e;
}

static asngn_err discovered_call(asngn_turn_state *t, const char *args,
                                 const astools_selected_command **selected, char **inner) {
  asmodel_json_value *obj = NULL;
  if (asmodel_json_parse(args, strlen(args), &obj)) return ASNGN_ERR_PROTOCOL;
  const asmodel_json_value *name = asmodel_json_object_get(obj, "tool");
  const asmodel_json_value *arguments = asmodel_json_object_get(obj, "arguments");
  const char *tool = asmodel_json_string_value(name);
  asngn_err e = ASNGN_ERR_PROTOCOL;
  if (t->discovered && tool && strlen(tool) == asmodel_json_string_length(name) &&
      asmodel_json_object_count(obj) == 2 && asmodel_json_typeof(arguments) == ASMODEL_JSON_OBJECT) {
    size_t n = astools_selection_count(t->tool_selection);
    for (size_t i = 0; i < n && i < DISCOVERY_MATCHES; i++) {
      const astools_selected_command *v = astools_selection_get(t->tool_selection, i);
      if (strcmp(tool, v->tool)) continue;
      *selected = v;
      *inner = asmodel_json_write(arguments, 0);
      e = *inner ? ASNGN_OK : ASNGN_ERR_NOMEM;
      break;
    }
  }
  asmodel_json_free(obj);
  return e;
}

static asngn_err control_args(const char *args, asngn_turn_state *t, asngn_step *step) {
  asmodel_json_value *obj = NULL;
  if (asmodel_json_parse(args, strlen(args), &obj)) return ASNGN_ERR_PROTOCOL;
  asngn_err e = ASNGN_ERR_PROTOCOL;
  size_t fields = asmodel_json_object_count(obj);
  if (asmodel_json_typeof(obj) != ASMODEL_JSON_OBJECT) goto out;
  if (step->kind == ASNGN_STEP_ANSWER) {
    if (!fields) e = ASNGN_OK;
    else if (fields == 1) {
      const asmodel_json_value *value = asmodel_json_object_get(obj, "blocked_reason");
      const char *why = asmodel_json_string_value(value);
      if (why && strlen(why) == asmodel_json_string_length(value) && strlen(why) <= 240 &&
          why[strspn(why, " \t\r\n")]) {
        step->text = core_strdup(why);
        e = step->text ? ASNGN_OK : ASNGN_ERR_NOMEM;
      }
    }
    goto out;
  }
  if (step->kind == ASNGN_STEP_PLAN) { /* checked when applied, so the model reads why */
    step->text = strlen(args) <= 8192 ? core_strdup(args) : NULL;
    e = step->text ? ASNGN_OK : ASNGN_ERR_PROTOCOL;
    goto out;
  }
  if (step->kind == ASNGN_STEP_OPEN) {
    e = asngn_blob_parse(obj, step);
    if (e == ASNGN_OK && (size_t)step->blob_n > t->s->blobs_n) e = ASNGN_ERR_PROTOCOL;
  } else {
    if (fields != 1) goto out;
    asmodel_json_value *v = asmodel_json_object_get(obj, "input");
    const char *s = asmodel_json_string_value(v);
    size_t n = asmodel_json_string_length(v);
    if (s && n && n <= ASNGN_STEP_TEXT_MAX && n == strlen(s)) {
      step->text = core_strdup(s);
      e = step->text ? ASNGN_OK : ASNGN_ERR_NOMEM;
    }
  }
out:
  asmodel_json_free(obj);
  return e;
}

asngn_err asngn_native_steps(asngn_ctx *c, asngn_turn_state *t,
                             const asngn_native_contract *contract, const asmodel_tool_calls *calls,
                             asngn_step steps[32]) {
  memset(steps, 0, sizeof(*steps) * 32);
  if (t->steps >= c->cfg.max_steps || !calls->count || calls->count > 32 ||
      calls->count > (size_t)(c->cfg.max_steps - t->steps))
    return ASNGN_ERR_LIMIT;
  /* The plan may accompany any one other call; it changes nothing but what
   * the user is shown. */
  size_t others = 0;
  for (size_t i = 0; i < calls->count; i++) others += strcmp(calls->calls[i].name, "asterism_plan") != 0;
  for (size_t i = 0; i < calls->count; i++) {
    const asmodel_tool_call *call = &calls->calls[i];
    size_t j;
    for (j = 0; j < contract->count && strcmp(call->name, contract->schemas[j].name); j++) {
    }
    if (j == contract->count) return ASNGN_ERR_PROTOCOL;
    const astools_selected_command *v = contract->commands[j];
    steps[i].kind = contract->kinds[j];
    if (!v && steps[i].kind == ASNGN_STEP_CALL) {
      asngn_err e = discovered_call(t, call->arguments, &v, &steps[i].call_args);
      if (e != ASNGN_OK)
        return asngn_seterr(c, e, "asterism_use requires a tool from the latest discovery and its argument object");
    }
    if (steps[i].kind == ASNGN_STEP_ANSWER && asngn_generation_needs_artifact(c, t))
      return asngn_seterr(c, ASNGN_ERR_PROTOCOL,
                          "asterism_finish is not available yet: write the requested file first");
    if (steps[i].kind == ASNGN_STEP_OPEN && !t->s->blobs_n)
      return asngn_seterr(c, ASNGN_ERR_PROTOCOL, "asterism_open: this session has no evidence blob");
    if (others > 1 && steps[i].kind != ASNGN_STEP_PLAN && (!v || !v->read_only || v->destructive))
      return asngn_seterr(c, ASNGN_ERR_PROTOCOL,
                          "native batch must contain only read-only, non-destructive tools");
    if (v) {
      if (!steps[i].call_args) steps[i].call_args = core_strdup(call->arguments);
      if (!steps[i].call_args) return ASNGN_ERR_NOMEM;
      astools_err ae = astools_selection_validate(t->tool_selection, v->tool, steps[i].call_args);
      if (ae != ASTOOLS_OK)
        return asngn_seterr(c, ASNGN_ERR_PROTOCOL, "native batch rejected before execution: %s",
                            astools_last_error(c->astools));
      const char *dot = strrchr(v->tool, '.');
      steps[i].call_ref = core_strndup(v->tool, (size_t)(dot - v->tool));
      steps[i].call_cmd = core_strdup(v->command);
      if (!steps[i].call_ref || !steps[i].call_cmd || !steps[i].call_args) return ASNGN_ERR_NOMEM;
    } else {
      asngn_err e = control_args(call->arguments, t, &steps[i]);
      if (e != ASNGN_OK) return asngn_seterr(c, e, "invalid arguments for %s", call->name);
    }
  }
  return ASNGN_OK;
}
