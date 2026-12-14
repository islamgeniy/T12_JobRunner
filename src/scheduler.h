/*
 * scheduler.h — job scheduling policy interface.
 * Owner: Amir (Scheduler and policy). Contract: docs/server.md §3.2.
 */
#ifndef SCHEDULER_H
#define SCHEDULER_H

#include <time.h>
#include "jobs.h"

/* Seconds of waiting in QUEUED state needed to gain +1 effective priority.
 * Prevents starvation of low-priority jobs (Details 1 §4.2). */
#define SCHED_AGING_STEP_SEC 5

/* Returns the QUEUED job that should run next, or NULL if none.
 * Called with table_lock held; walks jobs_at(0..jobs_count()-1).
 * Must not change anything: the server marks the job RUNNING itself.
 * FIFO = smallest num. May print trace lines with log_event() from server.h. */
job_t *sched_next(time_t now);

#endif /* SCHEDULER_H */
