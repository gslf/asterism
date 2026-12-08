// A growable string, and the escaping every view uses: whatever comes from the server or the user is written into
// HTML only through buf_esc (text and attribute values) or buf_url (URL parts).
#ifndef UI_BUF_H
#define UI_BUF_H

#include <stddef.h>

typedef struct {
    char *p;
    size_t n, cap;
} buf;

void buf_put(buf *b, const char *s, size_t n);
void buf_s(buf *b, const char *s);
void buf_f(buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void buf_esc(buf *b, const char *s);             // & < > " ' as entities
void buf_escn(buf *b, const char *s, size_t n);
void buf_url(buf *b, const char *s);             // percent-encodes all but letters, digits and -._~
void buf_clear(buf *b);                          // empty, keeping the memory
void buf_free(buf *b);
const char *buf_str(const buf *b);               // "" when nothing was written

#endif
