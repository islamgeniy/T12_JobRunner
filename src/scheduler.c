/*
 * scheduler.c — job scheduling policy (Priority with Aging, or FIFO).
 * Owner: Amir (Scheduler and policy).
 * Contract: docs/server.md §3.2.
 *
 * Policy:
 *   Default is Priority with Aging:
 *     effective_priority = job->prio + (wait_seconds / SCHED_AGING_STEP_SEC)
 *   Highest effective_priority runs first; ties break by smallest job->num
 *   (FIFO order). Because effective_priority grows with wait time, low-priority
 *   jobs cannot starve even under a steady stream of high-priority jobs.
 *
 *   To switch to pure FIFO for comparison or live demo, compile with
 *   -DSCHED_POLICY_FIFO (or uncomment #define SCHED_POLICY_FIFO below).
 */
#include "scheduler.h"
#include "server.h"

/* #define SCHED_POLICY_FIFO */

static long wait_seconds(const job_t *j, time_t now)
{
    if (now <= j->submitted)
        return 0;
    return (long)(now - j->submitted);
}

static int effective_priority(const job_t *j, time_t now)
{
#ifdef SCHED_POLICY_FIFO
    (void)j;
    (void)now;
    return 0;
#else
    long waited = wait_seconds(j, now);
    return j->prio + (int)(waited / SCHED_AGING_STEP_SEC);
#endif
}

job_t *sched_next(time_t now)
{
    int count = jobs_count();
    job_t *best = NULL;
    int best_eff = -1;
    long best_wait = 0;
    int queued_count = 0;

    for (int i = 0; i < count; i++) {
        job_t *j = jobs_at(i);
        int eff;
        long waited;

        if (j == NULL || j->state != JOB_QUEUED)
            continue;

        queued_count++;
        waited = wait_seconds(j, now);
        eff = effective_priority(j, now);

        if (best == NULL ||
            eff > best_eff ||
            (eff == best_eff && j->num < best->num)) {
            best = j;
            best_eff = eff;
            best_wait = waited;
        }
    }

    if (best != NULL) {
#ifdef SCHED_POLICY_FIFO
        log_event("sched[FIFO]: pick %s%d (prio=%d, wait=%lds, queued=%d)",
                  JOB_ID_PREFIX, best->num, best->prio, best_wait, queued_count);
#else
        log_event("sched[AGING]: pick %s%d (prio=%d, wait=%lds, eff=%d, queued=%d)",
                  JOB_ID_PREFIX, best->num, best->prio, best_wait, best_eff, queued_count);
#endif
    }

    return best;
}
