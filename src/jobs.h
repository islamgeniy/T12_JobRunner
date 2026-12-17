/*
 * jobs.h - the job table, the job states and the journal (Part 2).
 *
 * Team 12, SOC 3010 Operating Systems, Inha University in Tashkent.
 * Component: Durability and recovery.  Owner: Abdulloh.
 * Contract with the server: docs/server.md section 3.1 (names and types
 * here must stay exactly as there: server.c and scheduler.c call them).
 *
 * WHAT THIS MODULE DOES
 *   - Keeps ALL job records in ONE table (in the server's memory).
 *   - Every change of a job goes through ONE function: jobs_set_state().
 *   - jobs_set_state() writes the change into the journal (jobs.log) FIRST,
 *     changes the table SECOND, and the caller answers the client LAST.
 *   - At start, jobs_init() reads jobs.log from the top and builds the
 *     table again.  A job that was RUNNING goes back to QUEUED.
 *   - The output of a finished job is kept in its own file out/T12-<n>,
 *     written BEFORE the job is journalled as finished.
 *
 * LOCKING RULE (important)
 *   The table is shared by many threads.  server.c owns table_lock and
 *   calls every function of the table part below with table_lock held,
 *   so this module needs no lock of its own (docs/server.md section 1).
 *   Then the order of lines in jobs.log is the order of the changes.
 *   The output file functions are called WITHOUT the lock (they are slow).
 *
 * Only jobs.c includes journal.h (the given file, never changed).
 */
#ifndef JOBS_H
#define JOBS_H

#include <stddef.h>
#include <time.h>
#include "protocol.h"           /* MAX_CMD, MAX_OUTPUT, MAX_PRIORITY, JOB_ID_PREFIX */

/* ---- job states ------------------------------------------------- */

typedef enum {
    JOB_QUEUED, JOB_RUNNING,
    JOB_DONE,                   /* code = exit code            */
    JOB_KILLED_TIMEOUT,
    JOB_KILLED_SIGNAL,          /* code = signal number        */
    JOB_CANCELLED
} job_state_t;

typedef struct {
    int         num;            /* 7 for T12-7                                 */
    job_state_t state;
    int         code;           /* exit code (DONE) or signal (KILLED_SIGNAL)  */
    int         timeout;        /* seconds, >= 1                               */
    int         prio;           /* 0..9                                        */
    time_t      submitted;      /* FIFO order and aging. After a restart it is
                                   the time of the restart (the journal has
                                   no submit time).                            */
    char        cmd[MAX_CMD + 1];
    /* runtime only, never journalled; -1 / 0 after jobs_init: */
    int         worker;         /* workers[] slot running it, or -1            */
    int         cancel_requested;
} job_t;

/* ---- start (caller holds table_lock) ---------------------------- */

/* Call once, in main(), BEFORE listening.
 * Reads the journal, rebuilds the table, makes every RUNNING job QUEUED
 * (and journals that), opens the journal for adding lines, creates the
 * output folder out/.  journal_path: "jobs.log".  No file = empty table.
 * Prints nothing on stdout.  Returns 0, or -1 (error text on stderr):
 * then the server must not start. */
int    jobs_init(const char *journal_path);

/* ---- the table (caller holds table_lock) ------------------------ */

/* New QUEUED job with the next id.  Appends "SUBMIT T12-n t p cmd" FIRST,
 * then adds it to the table.  NULL if the journal line could not be
 * written or the job is not valid; then nothing changed.
 * Only after a job is returned may its id be sent to the client. */
job_t *jobs_submit(int timeout, int prio, const char *cmd);

job_t *jobs_find(int num);      /* NULL if never issued                        */
int    jobs_count(void);        /* for loops: jobs_at(0) .. jobs_at(count-1)   */
job_t *jobs_at(int i);          /* in id order; a job_t * never moves          */

/* THE one function that changes a state.  Allowed changes:
 *   QUEUED  -> RUNNING | CANCELLED
 *   RUNNING -> QUEUED (worker lost) | DONE | KILLED_TIMEOUT | KILLED_SIGNAL | CANCELLED
 * A finished job never changes again.
 * Journal first, table second.  Returns 0, or -1 (and no change) if the
 * journal failed or the change is not allowed.  code is used by DONE and
 * KILLED_SIGNAL only. */
int    jobs_set_state(job_t *j, job_state_t st, int code);

/* ---- text helpers (no lock needed) ------------------------------ */

int    jobs_is_final(const job_t *j);   /* DONE, KILLED_*, CANCELLED */

/* "QUEUED", "RUNNING", "DONE 3", "KILLED TIMEOUT", "KILLED SIGNAL 9",
 * "CANCELLED": exactly what status prints after the id. */
void   jobs_state_text(const job_t *j, char *buf, size_t size);

/* The reverse, used for REPORT lines and journal replay.
 * Returns 0, or -1 if the text is not one of the six states. */
int    jobs_parse_state(const char *text, job_state_t *st, int *code);

/* ---- output files out/T12-<n> (no lock needed) ------------------ */

/* Writes out/T12-<num> (at most MAX_OUTPUT bytes; more is cut off),
 * flushes it to the disk, and puts it in place in one step.  0 or -1. */
int    jobs_save_output(int num, const char *data, size_t n);

/* Reads out/T12-<num> into a new buffer (free() it) and its size into *n.
 * NULL if there is no file (for example CANCELLED while QUEUED) or on
 * an error. */
char  *jobs_load_output(int num, size_t *n);

#endif /* JOBS_H */
