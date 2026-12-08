// Times, sizes and counts as people read them. Times are seconds since 1970 (UTC); fmt_tz is the local offset.
#ifndef UI_FMT_H
#define UI_FMT_H

#include <stdbool.h>

#include "buf.h"

extern int fmt_tz;   // minutes east of UTC, set from the browser at start

void fmt_ago(buf *b, double t, double now);    // "just now", "5 min ago", "3 h ago", "yesterday", "12 Mar"
void fmt_when(buf *b, double t, double now);   // "in 25 min", "today 18:00", "tomorrow 09:30", "Mon 09:30", "12 Mar 09:30"
void fmt_size(buf *b, double bytes);           // "512 B", "1.2 KB", "3.4 MB"
void fmt_count(buf *b, long long v);           // 12,345
void fmt_secs(buf *b, double s, bool tenths);  // "8.4 s" ("8 s" without tenths), "1 min 13 s", "2 h 5 min"

#endif
