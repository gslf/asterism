// When an aster runs, written the way a person says it:
//   every 30m | every 2h | every 1d | every hour
//   every day at 08:00 | every weekday at 18:30 | every weekend at 10:00 | every mon,wed,fri at 9:15
#ifndef ASTERISM_AGENT_SCHEDULE_H
#define ASTERISM_AGENT_SCHEDULE_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    int every_min;   // interval in minutes; 0 for times of day
    int days;        // times of day: bit 0 = Sunday ... bit 6 = Saturday
    int minute;      // times of day: minutes after midnight, local time
} schedule;

bool sched_parse(const char *text, schedule *s, char *err, size_t errlen);
// The first run strictly after `after` (seconds since the epoch). Times of day follow the local time zone.
double sched_next(const schedule *s, double after);

#endif
