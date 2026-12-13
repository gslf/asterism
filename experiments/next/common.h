#include "chat.h"
#include "diag.h"
#include "engine_internal.h"
#include "util.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define ROOT "../../build/next/"
#define MODEL "../../models/qwen3.8-flash-next-q4q8.asterism.gguf"
static inline asterism_engine *open_cpu(void) {
  setenv("ASTERISM_CUDA", "0", 1);
  unsetenv("ASTERISM_IMATRIX");
  unsetenv("ASTERISM_DUMP_HIDDEN");
  asterism_opts opts;
  asterism_opts_default(&opts);
  opts.model_path = MODEL;
  opts.hotlist = ROOT "local.scores";
  opts.ctx = 2048;
  opts.cache_bytes = 32ull << 30;
  opts.state_dir = "off";
  opts.prefix_cache = 0;
  opts.read_ahead = false;
  char err[512];
  if (asterism_mem_available() < (44ull << 30))
    asterism_die("need 44 GiB of available RAM");
  asterism_engine *e = engine_open(&opts, err, sizeof(err));
  if (!e)
    asterism_die("%s", err);
  if (!e->mtp.present || e->gpu_head || e->gpu_experts || e->n_layer != 48 ||
      !e->two_stage)
    asterism_die("expected CPU Q4Q8 with MTP");
  return e;
}
static inline FILE *file(const char *path, const char *mode) {
  FILE *f = fopen(path, mode);
  if (!f)
    asterism_die("cannot open %s", path);
  return f;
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
