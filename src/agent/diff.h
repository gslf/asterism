// Line diffs (diff.c): what changed between two texts, as a unified diff and as counts of lines.
#ifndef ASTERISM_AGENT_DIFF_H
#define ASTERISM_AGENT_DIFF_H

#include <stdbool.h>
#include <stddef.h>

// The lines removed from a and added in b. out (may be NULL): a unified diff with 3 lines of context, malloc'ed,
// "" when the texts are the same. Texts too different to compare line by line count as all removed and all added.
void diff_lines(const char *a, size_t na, const char *b, size_t nb, int *removed, int *added, char **out);
bool diff_binary(const char *s, size_t n);   // not text: a NUL byte in its start

#endif
