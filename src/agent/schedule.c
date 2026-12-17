// Parsing schedules ("every 2h", "every mon,fri at 09:30") and finding the next run.
#define _GNU_SOURCE
#include "schedule.h"
#include "os.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *DAYS[] = {"sun", "mon", "tue", "wed", "thu", "fri", "sat"};

static int day_bit(const char *w) {
    for (int i = 0; i < 7; i++)
        if (!strncmp(w, DAYS[i], 3) && strlen(w) >= 3) return 1 << i;   // "mon", "monday", "mondays"
    if (!strcmp(w, "day") || !strcmp(w, "days")) return 0x7f;
    if (!strcmp(w, "weekday") || !strcmp(w, "weekdays")) return 0x3e;
    if (!strcmp(w, "weekend") || !strcmp(w, "weekends")) return 0x41;
    return 0;
}

static int unit_minutes(const char *u) {
    if (!*u || !strcmp(u, "m") || !strncmp(u, "min", 3)) return *u ? 1 : 0;
    if (!strcmp(u, "h") || !strcmp(u, "hr") || !strcmp(u, "hrs") || !strncmp(u, "hour", 4)) return 60;
    if (!strcmp(u, "d") || !strncmp(u, "day", 3)) return 1440;
    return 0;
}

bool sched_parse(const char *text, schedule *s, char *err, size_t errlen) {
    memset(s, 0, sizeof(*s));
    char low[256];
    size_t n = 0;
    for (const char *p = text; *p && n + 1 < sizeof(low); p++)   // lower case; commas become spaces
        low[n++] = *p == ',' ? ' ' : (char)tolower((unsigned char)*p);
    low[n] = 0;
    char *words[32];
    int nw = 0;
    char *save;
    for (char *t = strtok_r(low, " \t", &save); t && nw < 32; t = strtok_r(NULL, " \t", &save))
        if (strcmp(t, "and")) words[nw++] = t;
    if (nw < 2 || strcmp(words[0], "every")) goto bad;
    if (isdigit((unsigned char)words[1][0])) {      // every 30m | every 30 minutes
        char *unit;
        long k = strtol(words[1], &unit, 10);
        int um = unit_minutes(*unit ? unit : nw > 2 ? words[2] : "");
        if (k <= 0 || !um || nw > (*unit ? 2 : 3)) goto bad;
        s->every_min = (int)(k * um);
        return true;
    }
    if (nw == 2 && (!strcmp(words[1], "hour") || !strcmp(words[1], "minute"))) {
        s->every_min = words[1][0] == 'h' ? 60 : 1;
        return true;
    }
    int i = 1;
    for (; i < nw && strcmp(words[i], "at"); i++) {
        int b = day_bit(words[i]);
        if (!b) goto bad;
        s->days |= b;
    }
    if (!s->days || i + 2 != nw) goto bad;
    int h, m = 0;
    char tail = 0;
    if (sscanf(words[i + 1], "%d:%d%c", &h, &m, &tail) < 1 || tail || h < 0 || h > 23 || m < 0 || m > 59) goto bad;
    s->minute = h * 60 + m;
    return true;
bad:
    snprintf(err, errlen, "cannot read the schedule \"%s\"; examples: every 30m, every 2h, every day at 08:00, "
                          "every weekday at 18:00, every mon,fri at 09:30", text);
    return false;
}

double sched_next(const schedule *s, double after) {
    if (s->every_min) return after + s->every_min * 60.0;
    struct tm day;
    os_localtime(after, &day);
    for (int d = 0; d < 8; d++) {
        struct tm c = day;
        c.tm_mday += d;
        c.tm_hour = s->minute / 60;
        c.tm_min = s->minute % 60;
        c.tm_sec = 0;
        c.tm_isdst = -1;
        time_t when = mktime(&c);   // normalizes the day of month and fills tm_wday
        if ((s->days & (1 << c.tm_wday)) && (double)when > after) return (double)when;
    }
    return after + 86400;   // unreachable with a valid schedule
}
