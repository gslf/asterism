#ifndef ASTERISM_INTERNAL_SCHEDULE_H
#define ASTERISM_INTERNAL_SCHEDULE_H

#include "../asters.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../events.h"
#include "../os.h"
#include "../run.h"
#include "../schedule.h"
#include "../store.h"
#include "../telegram.h"

// Writers wake the scheduler after committing changes to disk.
extern pthread_mutex_t asters_mu;
extern pthread_cond_t asters_changed;

// asters.c
void schedule_update(const char *id, void (*change)(aster *cur, const aster *from), const aster *from);

// jobs.c
void schedule_set_next(aster *cur, const aster *from);
void schedule_start_fire(const char *id);

#endif
