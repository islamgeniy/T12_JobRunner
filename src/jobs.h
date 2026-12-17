/*
 * jobs.h - the job table, the job states and the journal (Part 2).
 *
 * Team 12, SOC 3010 Operating Systems, Inha University in Tashkent.
 * Component: Durability and recovery.  Owner: Abdulloh.
 *
 * WHAT THIS MODULE DOES
 *   - Keeps ALL job records in ONE table (in the server's memory).
 *   - Every change of a job goes through ONE function: set_state().
 *   - set_state() writes the change into the journal (jobs.log) FIRST,
 *     changes the table SECOND, and the caller answers the client LAST.
 *   - At start, jobs_init() reads jobs.log from the top and builds the
 *     table again.  A job that was RUNNING goes back to QUEUED.
 *   - The output of a finished job is kept in its own file out/T12-<n>,
 *     written BEFORE the job is journalled as finished.
 *
 * LOCKING RULE (important)
 *   The table is shared by many threads.  table_lock protects the table
 *   AND the journal order.  Every function below that says
 *   "caller holds table_lock" must be called with table_lock locked.
 *   Then the order of lines in jobs.log is the order of the changes.
 *   Functions that say "no lock needed" must NOT be called while you
 *   hold table_lock if they are slow (they write files).
 *
 * Only jobs.c includes journal.h (the given file, never changed).
 */
#ifndef JOBS_H
#define JOBS_H

#include <pthread.h>
#include <stddef.h>
#include <time.h>

/* ---- constants -------------------------------------------------- */

#define TEAM_NO 12                     /* ids are T12-1, T12-2, ...   */
#define JOBS_STR_(x) #x
#define JOBS_STR(x)  JOBS_STR_(x)
#define TEAM_PREFIX  "T" JOBS_STR(TEAM_NO) "-"

#ifndef MAX_CMD
#define MAX_CMD 3800                   /* longest command, in bytes   */
#endif
#ifndef MAX_OUTPUT
#define MAX_OUTPUT (16 * 1024 * 1024)  /* longest stored output (16 MiB) */
#endif
#ifndef MAX_JOBS
#define MAX_JOBS 100000                /* size of the table           */
#endif
#define JOB_MAX_TIMEOUT 999999999      /* seconds; keeps the line parsable */

/* ---- job states ------------------------------------------------- */

typedef enum {
    QUEUED,
    RUNNING,
    DONE,             /* code = exit code            */
    KILLED_TIMEOUT,
    KILLED_SIGNAL,    /* code = signal number        */
    CANCELLED
} state_t;

typedef struct {
    int     num;                /* 7 for T12-7                         */
    state_t state;
    int     code;               /* exit code (DONE) or signal number   */
    int     timeout, prio;
    time_t  submitted;          /* FIFO order and aging. After a restart
                                   it is the time of the restart.      */
    int     worker;             /* index of the worker running it, -1  */
    char    cmd[MAX_CMD + 1];
} job_t;

/* ---- return codes ----------------------------------------------- */

#define JOB_OK             0
#define JOB_ERR_JOURNAL  (-1)   /* could not write the journal: nothing changed */
#define JOB_ERR_STATE    (-2)   /* change not allowed (e.g. job is finished)    */
#define JOB_ERR_TIMEOUT  (-3)   /* timeout is not 1..JOB_MAX_TIMEOUT            */
#define JOB_ERR_PRIO     (-4)   /* priority is not 0..9                         */
#define JOB_ERR_BADCMD   (-5)   /* command is empty or has a newline            */
#define JOB_ERR_TOOLONG  (-6)   /* command is longer than MAX_CMD               */
#define JOB_ERR_FULL     (-7)   /* table is full                                */
#define JOB_ERR_IO       (-8)   /* could not write or read an output file       */

/* results of job_cancel() */
#define JOB_CANCEL_NOW         0  /* was QUEUED: now CANCELLED (journalled)     */
#define JOB_CANCEL_ASK_WORKER  1  /* is RUNNING: send CANCEL to the worker      */
#define JOB_CANCEL_TOO_LATE    2  /* already finished: ALREADY FINISHED         */

/* ---- the lock --------------------------------------------------- */

extern pthread_mutex_t table_lock;
extern pthread_cond_t  table_changed;   /* broadcast after EVERY change */

/* ---- start and stop --------------------------------------------- */

/* Call once, in main(), BEFORE listen() and before any other thread.
 * Reads the journal, rebuilds the table, makes every RUNNING job QUEUED
 * (and journals that), opens the journal for adding lines, creates the
 * output folder.  journal_path: use "jobs.log".  out_dir: use "out".
 * Prints nothing on stdout.  Returns 0, or -1 (error text on stderr):
 * then the server must not start. */
int  jobs_init(const char *journal_path, const char *out_dir);

/* Closes the journal.  Optional (the OS closes it at exit). */
void jobs_close(void);

/* After jobs_init(): how many jobs were found, how many were RUNNING
 * and went back to QUEUED.  For one log line after "listening". */
void jobs_recovered(int *total, int *requeued);

/* ---- the table (caller holds table_lock) ------------------------ */

int     job_count(void);              /* number of jobs in the table   */
job_t  *job_at(int i);                /* i = 0 .. job_count()-1, in id order */
job_t  *job_find(int num);            /* NULL if never issued          */
job_t  *job_find_id(const char *id);  /* "T12-7" -> job, or NULL       */

/* New job, state QUEUED.  Writes "SUBMIT ..." to the journal FIRST.
 * Returns JOB_OK and *out = the job, or a negative JOB_ERR_*.
 * Only after JOB_OK may the id be sent to the client. */
int  job_submit(int timeout, int prio, const char *cmd, job_t **out);

/* THE one function that changes a state.  Allowed changes:
 *   QUEUED  -> RUNNING | CANCELLED
 *   RUNNING -> QUEUED | DONE | KILLED_TIMEOUT | KILLED_SIGNAL | CANCELLED
 * A finished job never changes again.
 * Journal first, table second.  Returns JOB_OK, JOB_ERR_JOURNAL (nothing
 * changed) or JOB_ERR_STATE (nothing written).  code is used by DONE and
 * KILLED_SIGNAL only.  Wakes everybody sleeping on table_changed. */
int  set_state(job_t *j, state_t st, int code);

/* Dispatch: QUEUED -> RUNNING and remember the worker index.
 * Call it when you send RUN to the worker. */
int  job_start(job_t *j, int worker);

/* The REPORT of a worker (job must be RUNNING).  Saves the output to
 * out/T12-<n> first, then set_state().  NOTE: this writes a file while
 * you hold the lock.  For big outputs call job_output_save() BEFORE you
 * take the lock, then set_state() under the lock (also correct). */
int  job_finish(job_t *j, state_t st, int code, const char *out, size_t n);

/* cancel verb: see JOB_CANCEL_* above.  A negative value is an error. */
int  job_cancel(job_t *j);

/* The worker with this index is gone without BYE: all its RUNNING jobs
 * go back to QUEUED (journalled).  Returns how many, or -1 on error. */
int  jobs_requeue_worker(int worker);

/* ---- text helpers (no lock needed) ------------------------------ */

int  job_is_final(const job_t *j);                       /* 1 if finished */
void job_id_text(int num, char *buf, size_t size);       /* 7 -> "T12-7"  */
int  job_parse_id(const char *s);                        /* "T12-7" -> 7, else -1 */
/* "QUEUED", "RUNNING", "DONE 3", "KILLED TIMEOUT", "KILLED SIGNAL 9",
 * "CANCELLED" - exactly what status prints after the id. */
void job_state_text(const job_t *j, char *buf, size_t size);
/* Reverse of job_state_text (also reads the state of a worker REPORT).
 * Returns 0, or -1 if the text is not one of the six states. */
int  job_parse_state(const char *text, state_t *st, int *code);

/* ---- output files (no lock needed) ------------------------------ */

/* Writes out/T12-<num> (at most MAX_OUTPUT bytes; more is cut off),
 * flushes it to the disk, and puts it in place in one step. 0 or -1. */
int  job_output_save(int num, const char *data, size_t n);
/* Reads out/T12-<num> into a new buffer (free() it).  A job without a
 * file (for example CANCELLED while QUEUED) gives n = 0.  0 or -1. */
int  job_output_read(int num, char **data, size_t *n);

/* The protocol error line for a negative result, e.g. "ERR bad timeout". */
const char *jobs_err_reply(int err);

#endif /* JOBS_H */
