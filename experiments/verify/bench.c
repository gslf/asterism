#include "common.h"
#include "lab.h"
static int ids[512], count;
static bool emit(void *ud, int id) {
  if (count == 512)
    asterism_die("too many tokens");
  ids[count++] = id;
  return true;
}
static int prompt_ids(asterism_engine *e, const char *prompt, int *in) {
  jw w;
  jw_init(&w);
  jw_arr(&w);
  jw_obj(&w);
  jw_kstr(&w, "role", "user");
  jw_kstr(&w, "content", prompt);
  jw_obj_end(&w);
  jw_arr_end(&w);
  char err[512];
  jval *msgs = json_parse(w.buf, w.len, err, sizeof(err));
  char *text = chat_render(msgs, NULL, "none", true);
  int n = tok_encode(e->tok, text, strlen(text), true, in, 1024);
  if (n < 1 || n >= 1024)
    asterism_die("bad length");
  free(text);
  json_free(msgs);
  jw_free(&w);
  return n;
}
static void reset(asterism_engine *e) {
  q_state_reset(e);
  e->ck_pos = e->cm_pos = -1;
  memset(e->pred_valid, 0, sizeof(e->pred_valid));
  diag_reset();
  count = 0;
  stats = (counts){0};
  clear_history();
}
static float ref[256][Q_VOCAB], actual[256][Q_VOCAB];
static int limit, high, nref;
static char kind;
void audit(int pos, const float *s) {
  if (pos >= limit)
    return;
  memcpy(actual[pos], s, Q_VOCAB * sizeof(float));
  high = pos + 1;
}
static void run(asterism_engine *e, const char *name, int n, int *in, int round,
                int pos) {
  reset(e);
  high = 0;
  for (int i = 0; i < n; i++)
    if (flags & SMALL)
      remember(in + i, 1);
  e->opt.spec_k = (flags & EXTEND) ? 2 : 1;
  int stops[] = {engine_eos(e), engine_eot(e)};
  gen_opts g = {
      .max_tokens = limit, .stop_ids = stops, .n_stop = 2, .spec = true};
  sampler_default(&g.sp);
  g.sp.temperature = 0;
  g.sp.seed = 123;
  gen_result res;
  if (engine_generate(e, in, n, &g, emit, NULL, &res) || res.cached_tokens ||
      count != res.gen_tokens || count < 1 || high < count)
    asterism_die("unexpected generation");
  char path[256];
  snprintf(path, sizeof(path), ROOT "%s.ref", name);
  if (round == 0 && kind != 'R') {
    memcpy(ref, actual, count * sizeof(ref[0]));
    nref = count;
    if (kind == 'W') {
      FILE *f = file(path, "wb");
      fwrite(ref, sizeof(ref[0]), count, f);
      fclose(f);
    }
  }
  if (kind == 'R') {
    FILE *f = file(path, "rb");
    nref = fread(ref, sizeof(ref[0]), 256, f);
    fclose(f);
  }
  if (nref != count)
    asterism_die("length mismatch %s", name);
  for (int p = 0; p < count; p++) {
    stats.checks++;
    if (memcmp(ref[p], actual[p], sizeof(ref[p]))) {
      stats.mismatch++;
      for (int j = 0; j < Q_VOCAB; j++) {
        double d = fabs((double)ref[p][j] - actual[p][j]);
        if (!isfinite(d))
          asterism_die("nonfinite");
        if (d > stats.worst)
          stats.worst = d;
      }
    }
    if (argmax_f32(actual[p], Q_VOCAB) != ids[p])
      asterism_die("alignment");
  }
  if ((flags & ROTATE) && stats.rotates != res.drafted)
    asterism_die("snapshots");
  if ((flags & SMALL) && stats.small_steps != res.drafted)
    asterism_die("draft");
  double ms = 1000. / g_diag.tsc_hz;
  diag_counter *v = g_diag.stage[PH_VERIFY], *d = g_diag.stage[PH_DRAFT];
  printf("%s,%d,%d,%d,%d,%d,%d,%.8f,%.8f,%d,%d,%llu,%d,%d,%d,%d,%d,%lld,%d,%d,%"
         "g,%.6f,%.6f,%.6f,%.6f,%.6f,%llu,",
         name, round, pos, flags, first_rows, n, count, res.t_prefill,
         res.t_decode, res.drafted, res.accepted,
         (unsigned long long)g_diag.verify_steps, stats.extra, stats.extra_ok,
         stats.rotates, stats.rewind, stats.small_steps, stats.rows,
         stats.checks, stats.mismatch, stats.worst, d[DG_LM_HEAD].cycles * ms,
         v[DG_LM_HEAD].cycles * ms, v[DG_ATTN_CORE].cycles * ms,
         v[DG_EXPERT_WAIT].cycles * ms,
         (v[DG_EXPERT_HIT].cycles + v[DG_EXPERT_MISS].cycles) * ms,
         (unsigned long long)v[DG_PREFETCH].ssd_bytes);
  for (int p = 0; p < count; p++)
    printf("%s%d", p ? " " : "", ids[p]);
  putchar(',');
  for (int p = 0; p < count; p++) {
    size_t len;
    const char *s = tok_piece(e->tok, ids[p], &len);
    for (size_t j = 0; j < len; j++)
      printf("%02x", (unsigned char)s[j]);
  }
  puts("");
  fflush(stdout);
  fprintf(stderr, "%s r%d %x %.2f t/s %d/%d diff=%d\n", name, round, flags,
          count / res.t_decode, res.accepted, res.drafted, stats.mismatch);
}
int main(int argc, char **argv) {
  if (argc != 4)
    asterism_die("bench plan.tsv [S|W|R] head_rows");
  kind = argv[2][0];
  first_rows = atoi(argv[3]);
  if (first_rows < 1024 || first_rows >= Q_VOCAB)
    asterism_die("bad rows");
  FILE *f = file(argv[1], "r"), *table = file("data/mask.bin", "rb");
  if (fread(mask, 1, sizeof(mask), table) != sizeof(mask))
    asterism_die("table");
  fclose(table);
  asterism_engine *e = open_cpu();
  if (e->head_screen.type != ASTERISM_T_Q4L)
    asterism_die("need Q4L head");
  puts("name,round,pos,flags,width,prompt,tokens,prefill,decode,drafted,"
       "accepted,steps,extra,extra_ok,rotations,rewinds,small,rows,checked,"
       "mismatch,worst,draft_head_ms,main_head_ms,attention_ms,wait_ms,expert_"
       "ms,ssd,ids,hex");
  char *line = NULL;
  size_t cap = 0;
  while (getline(&line, &cap, f) > 0) {
    line[strcspn(line, "\r\n")] = 0;
    char *name = strtok(line, "\t"), *order = strtok(NULL, "\t"),
         *number = strtok(NULL, "\t"), *prompt = strtok(NULL, "\t");
    if (!prompt ||
        strspn(name, "abcdefghijklmnopqrstuvwxyz0123456789") != strlen(name))
      asterism_die("bad plan");
    limit = atoi(number);
    int in[1024], n = prompt_ids(e, prompt, in);
    if (limit < 1 || limit > 256)
      asterism_die("bad length");
    if (kind == 'S') {
      flags = 0;
      run(e, name, n, in, 0, 0);
    }
    for (int i = 0; order[i]; i++) {
      char tmp[] = {order[i], 0};
      flags = strtol(tmp, NULL, 36);
      run(e, name, n, in, kind == 'W' ? 0 : 1, i + 1);
    }
  }
  free(line);
  fclose(f);
  engine_close(e);
}
