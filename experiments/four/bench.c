#include "common.h"
#include "variants.h"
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
  filtered = decisions = skipped = 0;
}
static void generate(asterism_engine *e, const char *name, int limit, int *in,
                     int n) {
  reset(e);
  int stops[] = {engine_eos(e), engine_eot(e)};
  gen_opts g = {
      .max_tokens = limit, .stop_ids = stops, .n_stop = 2, .spec = true};
  sampler_default(&g.sp);
  g.sp.temperature = 0;
  g.sp.seed = 123;
  gen_result res;
  if (engine_generate(e, in, n, &g, emit, NULL, &res) || res.cached_tokens ||
      count != res.gen_tokens)
    asterism_die("generation");
  diag_counter *v = g_diag.stage[PH_VERIFY];
  printf("%s,%d,%d,%d,%.8f,%.8f,%d,%d,%llu,%.8f,%lld,%lld,%lld,%s,", name, mode,
         n, count, res.t_prefill, res.t_decode, res.drafted, res.accepted,
         (unsigned long long)v[DG_PREFETCH].ssd_bytes,
         v[DG_EXPERT_WAIT].cycles / g_diag.tsc_hz, skipped, decisions, filtered,
         res.finish_reason);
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
  fprintf(stderr, "%s %d %d %.2f t/s\n", name, mode, count,
          count / res.t_decode);
}
static double lse(const float *a, int *best) {
  int b = 0;
  for (int j = 1; j < Q_VOCAB; j++)
    if (a[j] > a[b])
      b = j;
  double sum = 0;
  for (int j = 0; j < Q_VOCAB; j++)
    sum += exp((double)a[j] - a[b]);
  *best = b;
  if (!isfinite(sum))
    asterism_die("nonfinite logits");
  return a[b] + log(sum);
}
// Same ground-truth continuation and same micro-batches in every variant.
static void forced(asterism_engine *e, const char *name, const int *in, int n,
                   const char *answer, int limit, FILE *out) {
  int tar[512], rows[2] = {0, 1};
  int len = tok_encode(e->tok, answer, strlen(answer), false, tar, 512);
  if (len < limit || limit > 512 || limit % 2)
    asterism_die("need %d targets for %s, have %d", limit, name, len);
  float *ref = asterism_malloc((size_t)limit * Q_VOCAB * sizeof(float));
  float *buf = asterism_malloc(2 * Q_VOCAB * sizeof(float));
  for (mode = BASE; mode <= MOE; mode++) {
    reset(e);
    diag_set_phase(PH_PREFILL);
    q_forward(e, in, n - 1, NULL, 0, NULL);
    diag_set_phase(PH_VERIFY);
    for (int p = 0; p < limit; p += 2) {
      int xy[2] = {p ? tar[p - 1] : in[n - 1], tar[p]};
      q_forward(e, xy, 2, rows, 2, buf);
      for (int i = 0; i < 2; i++) {
        int pos = p + i, b, a;
        float *x = ref + (size_t)pos * Q_VOCAB, *y = buf + (size_t)i * Q_VOCAB;
        if (!mode)
          memcpy(x, y, sizeof(float) * Q_VOCAB);
        double l0 = lse(x, &a), l1 = lse(y, &b), kl = 0, tv = 0;
        for (int j = 0; j < Q_VOCAB; j++) {
          double pr = exp(x[j] - l0), q = exp(y[j] - l1);
          kl += pr * ((x[j] - l0) - (y[j] - l1));
          tv += fabs(pr - q);
        }
        fprintf(out, "%s,%d,%d,%d,%d,%d,%.10g,%.10g,%.10g,%d\n", name, mode,
                pos, tar[pos], a, b, l1 - y[tar[pos]], kl, tv * .5,
                !memcmp(x, y, sizeof(float) * Q_VOCAB));
      }
    }
    fflush(out);
    fprintf(stderr, "%s %d scored\n", name, mode);
  }
  free(ref);
  free(buf);
}
int main(int argc, char **argv) {
  if (argc != 3)
    asterism_die("bench plan.tsv scores.csv");
  FILE *plan = file(argv[1], "r"), *scores = file(argv[2], "w");
  asterism_engine *e = open_cpu();
  load_variants(e);
  char *line = NULL;
  size_t cap = 0;
  puts("name,mode,prompt,tokens,prefill,decode,drafted,accepted,ssd,wait,"
       "skipped,decisions,filtered,finish,ids,hex");
  fprintf(scores, "name,mode,pos,target,base_top,top,nll,kl,tv,equal\n");
  while (getline(&line, &cap, plan) > 0) {
    line[strcspn(line, "\r\n")] = 0;
    char *name = strtok(line, "\t"), *order = strtok(NULL, "\t"),
         *number = strtok(NULL, "\t"), *prompt = strtok(NULL, "\t"),
         *answer = strtok(NULL, "\t");
    if (!prompt)
      asterism_die("bad plan");
    int limit = atoi(number), in[1024], n = prompt_ids(e, prompt, in);
    if (answer)
      forced(e, name, in, n, answer, limit, scores);
    else
      for (int i = 0; order[i]; i++) {
        mode = order[i] - '0';
        if (mode < 0 || mode > 4 || limit > 512)
          asterism_die("invalid mode");
        generate(e, name, limit, in, n);
      }
  }
  free(line);
  fclose(plan);
  fclose(scores);
  engine_close(e);
}
