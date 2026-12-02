#include "asngn_test.h"
#include "wal_fixture.h"
#include "engine_fx.h"
#include "native.h"
#include "blob.h"
#include "xcdn.h"

static void inspect_request_events(eng_fx *f, bool rejected) {
  char **events = NULL, requests[32][37];
  bool closed[32] = {0};
  size_t count = 0, request_n = 0, outcomes = 0, native = 0;
  ASSERT_OK(asngn_telemetry_tail(f->c, 256, &events, &count));
  for (size_t i = 0; i < count; i++) {
    xcdn_error_t error = {0};
    xcdn_document_t *doc = xcdn_parse(events[i], &error);
    ASSERT_TRUE(doc && doc->values_len == 1);
    const xcdn_value_t *v = doc->values[0]->value, *data = asngn_xfield(v, "data");
    const char *kind = asngn_xstr(asngn_xfield(v, "kind"));
    ASSERT_TRUE(kind);
    if (!strcmp(kind, "request_context")) {
      ASSERT_TRUE(request_n < 32);
      ASSERT_TRUE(asngn_xuuid(asngn_xfield(v, "span"), requests[request_n++]));
      ASSERT_EQ_STR(asngn_xstr(asngn_xfield(data, "admission")),
                    rejected ? "ASNGN_ERR_CONTEXT" : "ASNGN_OK");
      int64_t tools = 0, messages = 0;
      ASSERT_TRUE(asngn_xint(asngn_xfield(data, "tools"), &tools));
      ASSERT_TRUE(asngn_xint(asngn_xfield(data, "messages"), &messages));
      if (tools) {
        native++;
        ASSERT_TRUE(messages >= 3);
        ASSERT_EQ_STR(asngn_xstr(asngn_xfield(v, "session")), f->s->slug);
      }
      ASSERT_NOT_CONTAINS(events[i], "first observation");
      ASSERT_NOT_CONTAINS(events[i], "second observation");
    } else if (!strcmp(kind, "model_call") || !strcmp(kind, "model_not_run")) {
      char span[37]; bool dispatched = false;
      ASSERT_TRUE(asngn_xuuid(asngn_xfield(v, "span"), span));
      size_t j = 0;
      while (j < request_n && strcmp(span, requests[j])) j++;
      ASSERT_TRUE(j < request_n && !closed[j]);
      closed[j] = true; /* A second outcome cannot match an already closed span. */
      ASSERT_TRUE(asngn_xbool(asngn_xfield(data, "runtime_dispatch_attempted"), &dispatched));
      ASSERT_EQ_INT(dispatched, !rejected);
      ASSERT_EQ_STR(asngn_xstr(asngn_xfield(data, "outcome")),
                    rejected ? "ASNGN_ERR_CONTEXT" : "ASNGN_OK");
      outcomes++;
    }
    xcdn_document_free(doc);
  }
  ASSERT_EQ_INT(outcomes, request_n);
  /* Two action rounds, then the response pass over the same conversation. */
  ASSERT_TRUE(rejected ? outcomes == 1 : outcomes >= 4 && native == 3);
  char *path = os_path_join(f->c->root,"operations.xcdn");
  xcdn_document_t *operations = NULL;
  ASSERT_TRUE(path);
  ASSERT_OK(asngn_test_wal_load(f->c,path,&operations));
  for (size_t i = 0; i < request_n; i++) {
    size_t reserved = 0, settled = 0;
    char operation_id[37] = {0};
    for (size_t j = 0; operations && j < operations->values_len; j++) {
      const xcdn_value_t *v = operations->values[j]->value;
      const char *request = asngn_xstr(asngn_xfield(v,"request_id"));
      if (!request || strcmp(request,requests[i])) continue;
      const char *state = asngn_xstr(asngn_xfield(v,"state"));
      if (!strcmp(state,"reserved")) {
        reserved++;
        const char *id = asngn_xstr(asngn_xfield(v,"id"));
        ASSERT_TRUE(core_uuid_valid(id)); strcpy(operation_id,id);
      } else {
        settled++;
        ASSERT_EQ_STR(asngn_xstr(asngn_xfield(v,"id")),operation_id);
      }
    }
    ASSERT_EQ_INT(reserved,rejected ? 0 : 1);
    ASSERT_EQ_INT(settled,reserved);
  }
  free(path); xcdn_document_free(operations);
  asngn_strings_free(events, count);
}

static int queue_lookup(eng_fx *f, const char *calls) {
  return fake_model_push(&f->nano, "CLASS MODERATE | DETAIL NORMAL | MODE PLAN | TASK LOOKUP\n") &&
         fake_model_push_native(&f->stdm, calls);
}

TEST(native_calls_keep_correlated_results_and_use_the_generator) {
  eng_fx f;
  ASSERT_TRUE(eng_setup(&f, "echo", "routing: {native_actions:true}"));
  ASSERT_TRUE(f.c->cfg.native_actions);
  ASSERT_TRUE(queue_lookup(&f, "[{\"id\":\"read-1\",\"name\":\"fake.run\",\"arguments\":\"{"
                               "\\\"msg\\\":\\\"first observation\\\"}\"},"
                               "{\"id\":\"read-2\",\"name\":\"fake.run\",\"arguments\":\"{"
                               "\\\"msg\\\":\\\"second observation\\\"}\"}]"));
  ASSERT_TRUE(fake_model_push_native(
      &f.stdm, "[{\"id\":\"finish\",\"name\":\"asterism_finish\",\"arguments\":\"{}\"}]"));
  ASSERT_TRUE(fake_model_push(&f.stdm, "Both observations received.\n"));
  asngn_turn_result r = {0};
  ASSERT_OK(eng_turn(&f, "Inspect fake run twice", NULL, NULL, &r));
  ASSERT_EQ_STR(r.answer, "Both observations received.\n");
  ASSERT_EQ_INT(f.stdm.native_calls, 2);
  ASSERT_EQ_INT(f.light.calls, 0);
  ASSERT_CONTAINS(f.stdm.last_native_results, "read-1:");
  ASSERT_CONTAINS(f.stdm.last_native_results, "first observation");
  ASSERT_CONTAINS(f.stdm.last_native_results, "read-2:");
  ASSERT_CONTAINS(f.stdm.last_native_results, "second observation");
  ASSERT_EQ_INT(f.stdm.reasoning_seen[0], ASMODEL_REASONING_DEFAULT);
  asngn_stats stats;
  ASSERT_OK(asngn_get_stats(f.c, &stats));
  ASSERT_EQ_INT(stats.tool_calls, 2);
  inspect_request_events(&f, false);
  asngn_turn_result_free(&r);
  eng_drop(&f);
}

TEST(request_admission_failure_is_traced_without_inference) {
  eng_fx f;
  ASSERT_TRUE(eng_setup(&f, "echo", NULL));
  f.c->models[2].cfg.ctx = 64;
  asngn_turn_state turn = {.s=f.s, .phase=ASNGN_PHASE_ACTION};
  asmodel_text_input input;
  asmodel_input_pair(&input, "Instructions", "Request exceeding the available budget");
  char *out = NULL;
  ASSERT_ERR(asngn_generate_input(f.c, &turn, 2, ASNGN_TASK_ANSWER, &input.input,
      NULL, NULL, NULL, 128, NULL, NULL, &out, NULL, NULL), ASNGN_ERR_CONTEXT);
  ASSERT_TRUE(!out);
  ASSERT_EQ_INT(f.stdm.calls, 0);
  inspect_request_events(&f, true);
  eng_drop(&f);
}

TEST(native_batches_validate_before_the_first_effect) {
  const char *batches[] = {
      "[{\"id\":\"a\",\"name\":\"fake.run\",\"arguments\":\"{\\\"msg\\\":\\\"valid\\\"}\"},{\"id\":"
      "\"b\",\"name\":\"fake.run\",\"arguments\":\"{\\\"msg\\\":3}\"}]",
      "[{\"id\":\"a\",\"name\":\"fake.run\",\"arguments\":\"{\\\"msg\\\":\\\"valid\\\"}\"},{\"id\":"
      "\"b\",\"name\":\"fake.mut\",\"arguments\":\"{\\\"msg\\\":\\\"mutate\\\"}\"}]",
      "[{\"id\":\"a\",\"name\":\"asterism_clarify\",\"arguments\":\"{\\\"input\\\":\\\"ask\\\","
      "\\\"extra\\\":true}\"}]"};
  /* Nothing runs; the rejection goes back to the model, which may correct
   * itself in the next round. */
  for (size_t i = 0; i < sizeof batches / sizeof batches[0]; i++) {
    eng_fx f;
    ASSERT_TRUE(eng_setup(&f, "echo", "routing: {native_actions:true}"));
    ASSERT_TRUE(queue_lookup(&f, batches[i]));
    ASSERT_TRUE(fake_model_push_native(&f.stdm, "[{\"id\":\"z\",\"name\":\"asterism_finish\","
                                                "\"arguments\":\"{}\"}]"));
    asngn_turn_result r = {0};
    ASSERT_OK(eng_turn(&f, "Inspect fake tools", NULL, NULL, &r));
    ASSERT_TRUE(f.stdm.last_native_results &&
                strstr(f.stdm.last_native_results, "rejected before execution"));
    asngn_stats stats;
    ASSERT_OK(asngn_get_stats(f.c, &stats));
    ASSERT_EQ_INT(stats.tool_calls, 0);
    asngn_turn_result_free(&r);
    eng_drop(&f);
  }
}

TEST(native_final_text_reuses_the_observation_round_without_a_response_call) {
  eng_fx f;
  ASSERT_TRUE(eng_setup(&f, "echo", "routing: {native_actions:true}"));
  ASSERT_TRUE(queue_lookup(&f, "[{\"id\":\"read\",\"name\":\"fake.run\","
      "\"arguments\":\"{\\\"msg\\\":\\\"observed\\\"}\"}]"));
  ASSERT_TRUE(fake_model_push(&f.stdm, "L’osservazione è stata ricevuta. 🍵\n"));
  asngn_turn_result r = {0};
  ASSERT_OK(eng_turn(&f, "Inspect fake run", NULL, NULL, &r));
  ASSERT_EQ_STR(r.answer, "L’osservazione è stata ricevuta. 🍵\n");
  ASSERT_EQ_INT(f.stdm.calls, 2); ASSERT_EQ_INT(f.stdm.native_calls, 1);
  asngn_turn_result_free(&r); eng_drop(&f);
}

TEST(native_final_text_still_passes_the_response_protocol_gate) {
  eng_fx f;
  ASSERT_TRUE(eng_setup(&f, "echo", "routing: {native_actions:true}"));
  ASSERT_TRUE(queue_lookup(&f, "[{\"id\":\"read\",\"name\":\"fake.run\","
      "\"arguments\":\"{\\\"msg\\\":\\\"observed\\\"}\"}]"));
  ASSERT_TRUE(fake_model_push(&f.stdm, "CALL fake.run {msg: \"unexecuted\"}\n"));
  ASSERT_TRUE(fake_model_push(&f.stdm, "The observation was received.\n"));
  asngn_turn_result r = {0}; eng_sink sink = {0};
  ASSERT_OK(eng_turn(&f, "Inspect fake run", NULL, &sink, &r));
  ASSERT_EQ_STR(r.answer, "The observation was received.\n");
  ASSERT_EQ_INT(f.stdm.calls, 3);
  asngn_stats stats; ASSERT_OK(asngn_get_stats(f.c, &stats));
  ASSERT_EQ_INT(stats.tool_calls, 1);
  ASSERT_NOT_CONTAINS(sink.buf, "unexecuted");
  asngn_turn_result_free(&r); eng_drop(&f);
}

TEST(native_final_respects_the_response_budget_and_optional_reviewer) {
  for (int review = 0; review < 2; review++) {
    eng_fx f; ASSERT_TRUE(eng_setup(&f, "echo", "routing: {native_actions:true}"));
    if (review) f.c->cfg.judge = ASNGN_JUDGE_FULL;
    else f.c->cfg.normal_tokens = 8;
    ASSERT_TRUE(queue_lookup(&f, "[{\"id\":\"read\",\"name\":\"fake.run\","
        "\"arguments\":\"{\\\"msg\\\":\\\"observed\\\"}\"}]"));
    ASSERT_TRUE(fake_model_push(&f.stdm, "This unaccepted candidate is longer than eight tokens.\n"));
    ASSERT_TRUE(fake_model_push(&f.stdm, "Observed.\n"));
    if (review) {
      ASSERT_TRUE(fake_model_push(&f.light, "SCORE 2 | Missing the actual observation\n"));
      ASSERT_TRUE(fake_model_push(&f.light, "SCORE 9 | Clear and supported\n"));
    }
    asngn_turn_result r = {0}; eng_sink sink = {0};
    ASSERT_OK(eng_turn(&f, "Inspect fake run", NULL, &sink, &r));
    ASSERT_EQ_STR(r.answer, "Observed.\n"); ASSERT_EQ_INT(f.stdm.calls, 3);
    ASSERT_EQ_INT(f.light.calls, review ? 2 : 0);
    ASSERT_NOT_CONTAINS(sink.buf, "unaccepted candidate");
    asngn_turn_result_free(&r); eng_drop(&f);
  }
}

TEST(native_final_rechecks_verification_before_response_validation) {
  for (int changed = 0; changed < 2; changed++) {
    eng_fx f; ASSERT_TRUE(eng_setup(&f, "echo", "routing: {native_actions:true}"));
    asngn_turn_state t = {.s=f.s, .gen_slot=2, .phase=ASNGN_PHASE_RESPONSE,
        .detail=ASNGN_DETAIL_NORMAL, .artifact_written=true, .verification_attempted=true,
        .verification_ok=true, .native_answer_tokens=3, .native_answer_cap=128};
    t.prof.task = ASNGN_RTASK_DEBUG; t.user_msg = core_strdup("Report the verification");
    t.native_answer = core_strdup("Verified observation."); t.led.gt_decision = 17;
    ASSERT_OK(asngn_workspace_snapshot(&f.s->workspace, NULL));
    memcpy(t.verification_snapshot, f.s->workspace.fingerprint, 65);
    ASSERT_TRUE(asngn_native_answer_eligible(f.c, &t));
    char path[512]; snprintf(path, sizeof path, "%s/changed.c", f.ws_raw);
    if (changed) ASSERT_OK(os_write_file(path, "external change", 15));
    ASSERT_TRUE(fake_model_push(&f.stdm, "Verification is stale.\n"));
    size_t aux = 0;
    ASSERT_OK(asngn_answer_run(f.c, &t, &aux));
    ASSERT_EQ_STR(t.answer, changed ? "Verification is stale.\n" : "Verified observation.");
    ASSERT_EQ_INT(f.stdm.calls, changed); ASSERT_TRUE(!t.native_answer);
    ASSERT_EQ_INT(t.verification_ok, !changed);
    ASSERT_EQ_INT(t.led.gt_decision, 17);
    if (!changed) ASSERT_EQ_INT(t.led.gt_answer, 0); /* No duplicate charge for reuse. */
    asngn_turn_state_free(&t); eng_drop(&f);
  }
}

TEST(native_free_text_cannot_bypass_artifact_or_empty_output_gates) {
  for (int artifact = 0; artifact < 2; artifact++) {
    eng_fx f; ASSERT_TRUE(eng_setup(&f, "echo", "routing: {native_actions:true}"));
    ASSERT_TRUE(fake_model_push(&f.nano, artifact ?
        "CLASS MODERATE | DETAIL NORMAL | MODE PLAN | TASK GENERATE\n" :
        "CLASS MODERATE | DETAIL NORMAL | MODE PLAN | TASK LOOKUP\n"));
    ASSERT_TRUE(fake_model_push(&f.stdm, artifact ? "Created the requested artifact.\n" : " \n"));
    asngn_turn_result r = {0}; eng_sink sink = {0};
    ASSERT_ERR(eng_turn(&f, artifact ? "Create a file" : "Inspect fake tools", NULL, &sink, &r),
        artifact ? ASNGN_ERR_MODEL : ASNGN_ERR_PROTOCOL);
    /* The required-tools contract rejects missing calls in ⁂ asmodel first. */
    ASSERT_EQ_INT(f.stdm.calls, 1);
    ASSERT_NOT_CONTAINS(sink.buf, "Created the requested");
    asngn_stats stats; ASSERT_OK(asngn_get_stats(f.c, &stats)); ASSERT_EQ_INT(stats.tool_calls, 0);
    asngn_turn_result_free(&r); eng_drop(&f);
  }
}

TEST(native_error_never_executes_partial_proposals) {
  asngn_err errors[] = {ASNGN_ERR_LIMIT, ASNGN_ERR_CANCELLED, ASNGN_ERR_TIMEOUT};
  for (size_t i = 0; i < 3; i++) {
    eng_fx f;
    ASSERT_TRUE(eng_setup(&f, "echo", "routing: {native_actions:true}"));
    f.stdm.native_error = errors[i];
    ASSERT_TRUE(queue_lookup(&f, "[{\"id\":\"a\",\"name\":\"fake.run\",\"arguments\":\"{"
                                 "\\\"msg\\\":\\\"no effect\\\"}\"}]"));
    asngn_turn_result r = {0};
    if (errors[i] == ASNGN_ERR_LIMIT) {
      /* A response cut at the ceiling runs nothing; the model is told and goes on. */
      ASSERT_TRUE(fake_model_push(&f.stdm, "Nothing ran.\n"));
      ASSERT_OK(eng_turn(&f, "Inspect fake run", NULL, NULL, &r));
      ASSERT_CONTAINS(f.stdm.last_state, "was cut off at the");
    } else {
      ASSERT_ERR(eng_turn(&f, "Inspect fake run", NULL, NULL, &r), errors[i]);
    }
    asngn_stats stats;
    ASSERT_OK(asngn_get_stats(f.c, &stats));
    ASSERT_EQ_INT(stats.tool_calls, 0);
    asngn_turn_result_free(&r);
    eng_drop(&f);
  }
}

typedef struct { char log[8192]; } live_log;
static void live_log_cb(const asngn_stream_event *event, void *ud) {
  static const char *const names[] = {"output", "reasoning", "notice", "thinking", "draft",
                                      "tool_start", "tool_input", "tool", "tool_result", "plan", "model_wait"};
  live_log *l = ud;
  size_t n = strlen(l->log);
  snprintf(l->log + n, sizeof l->log - n, "<%s>%s\n", names[event->kind], event->text);
}

/* What the user can follow while a turn runs: the plan first, then every
 * call as it is written, as it runs and how it ended. */
TEST(native_turn_shows_its_plan_and_every_call_live) {
  eng_fx f;
  ASSERT_TRUE(eng_setup(&f, "echo", "safety: { autoconfirm: \"allow\" }, routing: {native_actions:true}"));
  ASSERT_TRUE(queue_lookup(&f, "[{\"id\":\"p1\",\"name\":\"asterism_plan\",\"arguments\":"
                               "\"{\\\"steps\\\":[\\\"Run the tool\\\",\\\"Report\\\"]}\"}]"));
  ASSERT_TRUE(fake_model_push_native(&f.stdm,
      "[{\"id\":\"p2\",\"name\":\"asterism_plan\",\"arguments\":\"{\\\"current\\\":2}\"},"
      "{\"id\":\"m1\",\"name\":\"fake.mut\",\"arguments\":\"{\\\"msg\\\":\\\"seen\\\"}\"}]"));
  ASSERT_TRUE(fake_model_push(&f.stdm, "Premature report.\n"));
  ASSERT_TRUE(fake_model_push_native(&f.stdm,
      "[{\"id\":\"early\",\"name\":\"asterism_finish\",\"arguments\":\"{}\"}]"));
  ASSERT_TRUE(fake_model_push_native(&f.stdm,
      "[{\"id\":\"p3\",\"name\":\"asterism_plan\",\"arguments\":\"{\\\"current\\\":3}\"}]"));
  ASSERT_TRUE(fake_model_push(&f.stdm, "Done.\n"));
  ASSERT_TRUE(fake_model_push(&f.stdm, "Done.\n")); /* unverified change: a response pass follows */
  live_log log = {{0}};
  asngn_task *task = NULL;
  asngn_turn_result r = {0};
  ASSERT_OK(asngn_submit_stream(f.s, "Inspect fake tools", NULL, live_log_cb, &log, &task));
  ASSERT_OK(asngn_task_wait(task, 60000, &r));
  asngn_task_free(task);
  ASSERT_CONTAINS(log.log, "<thinking>considering");
  ASSERT_CONTAINS(log.log, "<tool_start>asterism_plan");
  ASSERT_CONTAINS(log.log, "<plan>[>] Run the tool\n[ ] Report");
  ASSERT_CONTAINS(log.log, "<plan>[x] Run the tool\n[>] Report");
  ASSERT_CONTAINS(log.log, "<tool_input>{\"msg\":\"seen\"}");
  ASSERT_CONTAINS(log.log, "<tool>fake.mut msg=seen");
  ASSERT_CONTAINS(log.log, "<tool_result>ok");
  ASSERT_CONTAINS(log.log, "<output>Done.");
  ASSERT_NOT_CONTAINS(log.log, "<output>Premature report.");
  ASSERT_CONTAINS(log.log, "Step 2 of 2 is still open");
  /* the plan and one other call shared a response; the model reads its plan back */
  ASSERT_CONTAINS(f.stdm.last_state, "1 done: Run the tool; 2 done: Report;");
  asngn_stats stats;
  ASSERT_OK(asngn_get_stats(f.c, &stats));
  ASSERT_EQ_INT(stats.tool_calls, 1);
  asngn_turn_result_free(&r);
  eng_drop(&f);
}

TEST(native_open_plan_can_finish_with_a_concrete_blocker) {
  eng_fx f;
  ASSERT_TRUE(eng_setup(&f, "echo", "routing: {native_actions:true}"));
  ASSERT_TRUE(queue_lookup(&f, "[{\"id\":\"p\",\"name\":\"asterism_plan\",\"arguments\":"
                               "\"{\\\"steps\\\":[\\\"Inspect\\\",\\\"Verify\\\"]}\"}]"));
  ASSERT_TRUE(fake_model_push_native(&f.stdm,
      "[{\"id\":\"f\",\"name\":\"asterism_finish\",\"arguments\":"
      "\"{\\\"blocked_reason\\\":\\\"Device is disconnected\\\"}\"}]"));
  ASSERT_TRUE(fake_model_push(&f.stdm, "Verification blocked because the device is disconnected.\n"));
  asngn_turn_result r = {0};
  ASSERT_OK(eng_turn(&f, "Inspect fake tools", NULL, NULL, &r));
  ASSERT_CONTAINS(r.answer, "device is disconnected");
  ASSERT_CONTAINS(f.stdm.last_state, "Device is disconnected");
  ASSERT_EQ_INT(f.s->plan.current, 1);
  asngn_turn_result_free(&r);
  eng_drop(&f);
}

/* A plan the engine cannot use changes nothing; the model reads why. */
TEST(native_plan_without_steps_is_refused_and_explained) {
  eng_fx f;
  ASSERT_TRUE(eng_setup(&f, "echo", "routing: {native_actions:true}"));
  ASSERT_TRUE(queue_lookup(&f, "[{\"id\":\"p1\",\"name\":\"asterism_plan\",\"arguments\":"
                               "\"{\\\"current\\\":2}\"}]"));
  ASSERT_TRUE(fake_model_push_native(&f.stdm, "[{\"id\":\"z\",\"name\":\"asterism_finish\","
                                              "\"arguments\":\"{}\"}]"));
  ASSERT_TRUE(fake_model_push(&f.stdm, "No plan was needed.\n"));
  asngn_turn_result r = {0};
  ASSERT_OK(eng_turn(&f, "Inspect fake tools", NULL, NULL, &r));
  ASSERT_CONTAINS(f.stdm.last_native_results, "p1:[rejected] asterism_plan: there is no plan yet");
  ASSERT_CONTAINS(f.stdm.last_state, "Plan: none.");
  asngn_turn_result_free(&r);
  eng_drop(&f);
}

TEST(native_discovery_changes_the_available_contract) {
  eng_fx f;
  ASSERT_TRUE(eng_setup(&f, "echo", "routing: {native_actions:true}"));
  f.c->cfg.tool_limit = 1;
  ASSERT_TRUE(queue_lookup(&f, "[{\"id\":\"discover\",\"name\":\"asterism_discover\",\"arguments\":"
                               "\"{\\\"input\\\":\\\"fake run\\\"}\"}]"));
  ASSERT_TRUE(
      fake_model_push_native(&f.stdm, "[{\"id\":\"read\",\"name\":\"fake.run\",\"arguments\":\"{"
                                      "\\\"msg\\\":\\\"discovered\\\"}\"}]"));
  ASSERT_TRUE(fake_model_push_native(
      &f.stdm, "[{\"id\":\"finish\",\"name\":\"asterism_finish\",\"arguments\":\"{}\"}]"));
  ASSERT_TRUE(fake_model_push(&f.stdm, "Found the inspection tool.\n"));
  asngn_turn_result r = {0};
  ASSERT_OK(eng_turn(&f, "fake mut", NULL, NULL, &r));
  ASSERT_CONTAINS(f.stdm.last_native_results, "discovered");
  asngn_turn_result_free(&r);
  eng_drop(&f);
}

TEST(native_compact_discovery_reports_completion_and_uses_selected_schema) {
  eng_fx f;
  ASSERT_TRUE(eng_setup(&f, "echo", "routing: {native_actions:true}"));
  f.c->cfg.astools_core = core_strdup("fake.mut");
  /* The registry is already open with polling off. Explicit discovery must
   * resolve packages installed since that snapshot. */
  ASSERT_TRUE(asngn_fix_registry(f.reg_raw, "extra", eng_tool_path(), "echo"));
  ASSERT_TRUE(queue_lookup(&f, "[{\"id\":\"d\",\"name\":\"asterism_discover\",\"arguments\":"
                               "\"{\\\"input\\\":\\\"extra.run\\\"}\"}]"));
  ASSERT_TRUE(fake_model_push_native(&f.stdm,
      "[{\"id\":\"bad\",\"name\":\"asterism_use\",\"arguments\":"
      "\"{\\\"tool\\\":\\\"unknown.run\\\",\\\"arguments\\\":{}}\"}]"));
  ASSERT_TRUE(fake_model_push_native(&f.stdm,
      "[{\"id\":\"ok\",\"name\":\"asterism_use\",\"arguments\":"
      "\"{\\\"tool\\\":\\\"extra.run\\\",\\\"arguments\\\":{\\\"msg\\\":\\\"fresh\\\"}}\"}]"));
  ASSERT_TRUE(fake_model_push_native(&f.stdm,
      "[{\"id\":\"end\",\"name\":\"asterism_finish\",\"arguments\":\"{}\"}]"));
  ASSERT_TRUE(fake_model_push(&f.stdm, "Finished.\n"));
  live_log log = {{0}};
  asngn_task *task = NULL;
  asngn_turn_result r = {0};
  ASSERT_OK(asngn_submit_stream(f.s, "Inspect fake tools", NULL, live_log_cb, &log, &task));
  ASSERT_OK(asngn_task_wait(task, 60000, &r));
  asngn_task_free(task);
  const char *started = strstr(log.log, "<tool>asterism.discover");
  ASSERT_TRUE(started);
  const char *finished = strstr(started, "<tool_result>ok: completed in");
  ASSERT_TRUE(finished && strstr(finished, "<model_wait>waiting for first model output"));
  ASSERT_CONTAINS(f.stdm.last_native_results, "asterism_use requires a tool");
  ASSERT_CONTAINS(f.stdm.last_native_results, "fresh");
  asngn_stats stats;
  ASSERT_OK(asngn_get_stats(f.c, &stats));
  ASSERT_EQ_INT(stats.tool_calls, 1);
  asngn_turn_result_free(&r);
  eng_drop(&f);
}

TEST(native_contracts_preserve_profiles_and_artifact_gates) {
  eng_fx f;
  ASSERT_TRUE(eng_setup(&f, "echo", NULL));
  asngn_turn_state t = {
      .s = f.s, .gen_slot = 2, .security_profile = ASNGN_SECURITY_CODING_READONLY};
  ASSERT_OK(asngn_tools_select(f.c, &t, "fake mut"));
  asngn_native_contract *contract = calloc(1, sizeof *contract);
  ASSERT_TRUE(contract != NULL);
  ASSERT_OK(asngn_native_contract_build(f.c, &t, true, contract));
  for (size_t i = 0; i < contract->count; i++)
    ASSERT_NOT_CONTAINS(contract->schemas[i].description, "fake.mut:");
  t.security_profile = ASNGN_SECURITY_CODING_SANDBOXED;
  t.prof.task = ASNGN_RTASK_GENERATE;
  ASSERT_OK(asngn_native_contract_build(f.c, &t, true, contract));
  /* Offered (a stable function list), but refused before any effect. */
  bool offered = false;
  for (size_t i = 0; i < contract->count; i++)
    offered |= !strcmp(contract->schemas[i].name, "asterism_finish");
  ASSERT_TRUE(offered);
  asmodel_tool_calls proposed = {0};
  proposed.calls[0] = (asmodel_tool_call){"f", "asterism_finish", "{}"};
  proposed.count = 1;
  asngn_step steps[32];
  ASSERT_ERR(asngn_native_steps(f.c, &t, contract, &proposed, steps), ASNGN_ERR_PROTOCOL);
  ASSERT_CONTAINS(asngn_last_error(f.c), "write the requested file first");
  for (size_t i = 0; i < 32; i++) asngn_step_free(&steps[i]);
  asngn_step finish = {.kind = ASNGN_STEP_ANSWER};
  bool done = false;
  ASSERT_ERR(asngn_action_apply(f.c, &t, &finish, false, false, false, &done), ASNGN_ERR_PROTOCOL);
  ASSERT_TRUE(!done);
  t.cancel = 1;
  ASSERT_ERR(asngn_action_apply(f.c, &t, &finish, false, false, false, &done), ASNGN_ERR_CANCELLED);
  free(contract);
  asngn_turn_state_free(&t);
  eng_drop(&f);
}

TEST(cold_resume_indexes_large_old_tools_and_keeps_warm_results_inline) {
  eng_fx f;
  ASSERT_TRUE(eng_setup_asper(&f, "echo", ""));
  char output[9000];
  memset(output, 'x', sizeof output - 1);
  output[sizeof output - 1] = 0;
  asngn_native_thread th = {0};
  ASSERT_OK(asngn_native_thread_add(&th, 'u', NULL, NULL, "read the file"));
  ASSERT_OK(asngn_native_thread_add(&th, 'c', "first", "fs_read", "{}"));
  ASSERT_OK(asngn_native_thread_add(&th, 'r', "first", NULL, output));
  ASSERT_OK(asngn_native_thread_add(&th, 'c', "second", "proc_run", "{}"));
  ASSERT_OK(asngn_native_thread_add(&th, 'r', "second", NULL, "compiler exit 0"));
  ASSERT_OK(asngn_native_thread_add(&th, 'a', NULL, NULL, "compiled"));
  ASSERT_OK(asngn_native_resume(f.s, &th));
  ASSERT_TRUE(!th.v[1].archive_index && !f.s->blobs_n);
  th.archive_end = th.n;
  ASSERT_OK(asngn_native_resume(f.s, &th));
  ASSERT_EQ_INT(th.v[1].archived_messages, 4);
  ASSERT_EQ_STR(th.v[2].text, output);
  ASSERT_EQ_INT(f.s->blobs_n, 1);
  const char *entry = strstr(th.v[1].archive_index, "proc_run@");
  ASSERT_TRUE(entry);
  size_t offset = (size_t)strtoul(entry + strlen("proc_run@"), NULL, 10);
  char *slice = NULL;
  ASSERT_OK(asngn_blob_read(f.c, &f.s->blobs[0], offset, 512, &slice));
  ASSERT_CONTAINS(slice, "Call proc_run\n{}\nResult proc_run\ncompiler exit 0");
  free(slice);
  /* A large result added in the live turn was sent inline. Reopening must
   * rebuild that same request prefix, including the earlier evidence index. */
  ASSERT_OK(asngn_native_thread_add(&th, 'u', NULL, NULL, "read the next file"));
  ASSERT_OK(asngn_native_thread_add(&th, 'c', "third", "fs_read", "{}"));
  ASSERT_OK(asngn_native_thread_add(&th, 'r', "third", NULL, output));
  asngn_turn_state t = {.s = f.s, .gen_slot = 0};
  f.c->models[0].cfg.ctx = 262144;
  t.native_pending = malloc(sizeof th);
  ASSERT_TRUE(t.native_pending);
  *t.native_pending = th;
  ASSERT_OK(asngn_native_thread_commit(f.c, &t, "done"));
  asngn_session_clear_blobs(f.s);
  ASSERT_OK(asngn_native_thread_load(f.s, &th));
  ASSERT_EQ_INT(th.archive_end, 6);
  ASSERT_OK(asngn_native_resume(f.s, &th));
  ASSERT_TRUE(th.v[1].archive_index && !th.v[7].archive_index);
  ASSERT_EQ_STR(th.v[8].text, output);
  asngn_native_thread_free(&th);
  eng_drop(&f);
}

TEST_LIST = {TEST_ENTRY(cold_resume_indexes_large_old_tools_and_keeps_warm_results_inline),
             TEST_ENTRY(native_calls_keep_correlated_results_and_use_the_generator),
             TEST_ENTRY(request_admission_failure_is_traced_without_inference),
             TEST_ENTRY(native_final_text_reuses_the_observation_round_without_a_response_call),
             TEST_ENTRY(native_final_text_still_passes_the_response_protocol_gate),
             TEST_ENTRY(native_final_respects_the_response_budget_and_optional_reviewer),
             TEST_ENTRY(native_final_rechecks_verification_before_response_validation),
             TEST_ENTRY(native_free_text_cannot_bypass_artifact_or_empty_output_gates),
             TEST_ENTRY(native_batches_validate_before_the_first_effect),
             TEST_ENTRY(native_error_never_executes_partial_proposals),
             TEST_ENTRY(native_turn_shows_its_plan_and_every_call_live),
             TEST_ENTRY(native_open_plan_can_finish_with_a_concrete_blocker),
             TEST_ENTRY(native_plan_without_steps_is_refused_and_explained),
             TEST_ENTRY(native_discovery_changes_the_available_contract),
             TEST_ENTRY(native_compact_discovery_reports_completion_and_uses_selected_schema),
             TEST_ENTRY(native_contracts_preserve_profiles_and_artifact_gates)};
RUN_ALL_TESTS()
