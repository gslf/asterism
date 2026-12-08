// Markdown to HTML for the model's replies (see md.c for what it covers). The output is always safe to insert.
#ifndef UI_MD_H
#define UI_MD_H

#include <stdbool.h>

#include "buf.h"

void md_render(buf *b, const char *src);
void md_inline(buf *b, const char *s, size_t n);   // one line: code, bold, italic, links

#endif
