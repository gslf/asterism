/* Preserve every captured byte; strings cannot silently hide a NUL or invalid UTF-8. */
#include "core.h"
#include "sdk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int stream(xcdn_value_t *v, const char *name, const char *data, size_t n, int truncated) {
  int binary = !core_utf8_valid(data, n);
  /* Terminal escape sequences and other raw control bytes cannot travel
   * literally in XCDN strings. Preserve them in the binary representation. */
  for (size_t i = 0; !binary && i < n; i++) {
    unsigned char ch = (unsigned char)data[i];
    binary = ch < 0x20 && ch != '\r' && ch != '\n' && ch != '\t';
  }
  char *encoded = binary ? core_base64_encode((const uint8_t *)data, n) : NULL;
  if (binary && !encoded)
    return -1;
  int e = astd_set_str(v, name, binary ? encoded : data);
  char key[32];
  snprintf(key, sizeof key, "%s_encoding", name);
  e |= astd_set_str(v, key, binary ? "base64" : "utf8");
  snprintf(key, sizeof key, "%s_bytes", name);
  e |= astd_set_int(v, key, (int64_t)n);
  snprintf(key, sizeof key, "%s_truncated", name);
  e |= astd_set_bool(v, key, truncated);
  free(encoded);
  return e;
}
int astd_run_output(xcdn_value_t *v, const astd_run_res *r) {
  return stream(v, "stdout", r->out ? r->out : "", r->out_n, r->out_trunc) |
         stream(v, "stderr", r->err ? r->err : "", r->err_n, r->err_trunc);
}
