/*
 * jobs.c - the job table, the job states and the journal (Part 2).
 *
 * Team 12, SOC 3010 Operating Systems, Inha University in Tashkent.
 * Component: Durability and recovery.  Owner: Abdulloh.
 * Contract with the server: docs/server.md section 3.1.
 *
 * Journal line format (docs/protocol.md section 4.3):
 *     SUBMIT T12-7 10 0 sort big.txt      id, timeout, priority, command
 *     STATE T12-7 RUNNING
 *     STATE T12-7 QUEUED
 *     STATE T12-7 DONE 0
 *     STATE T12-7 KILLED TIMEOUT
 *     STATE T12-7 KILLED SIGNAL 9
 *     STATE T12-7 CANCELLED
 * Fields are separated by ONE space. The command is the rest of the line.
 *
 * Three rules that make "no accepted job is lost" true:
 *   1. WRITE FIRST: journal_append() (with fsync) before the table changes.
 *   2. apply() only changes the table. It NEVER writes the journal, so the
 *      replay at start does not write every line a second time.
 *   3. The caller answers the client only AFTER jobs_submit() returned a job
 *      or jobs_set_state() returned 0.
 *
 * Locking: server.c holds its table_lock around every call of the table
 * functions (jobs_init included), so this file takes no lock itself.
 */
#include "jobs.h"
#include "journal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define JL       4096                   /* size of a line buffer (journal max 4095 + 1) */
#define MAX_JOBS 100000                 /* size of the table                            */
#define OUT_DIR  "out"                  /* one file per finished job: out/T12-<n>       */

static job_t *jobs[MAX_JOBS];           /* every job is its own malloc: a job_t *
                                           never moves while the server runs   */
static int  njobs    = 0;
static int  next_num = 1;               /* the next id to give out             */
static int  jfd      = -1;              /* journal, open for adding lines      */

/* ================================================================== */
/* small helpers                                                      */
/* ================================================================== */

/* Reads 1..9 digits (nothing else: no sign, no space).
 * *end points to the first byte after the digits. 0 = ok, -1 = bad. */
static int parse_uint(const char *s, int *val, const char **end)
{
    int  digits = 0;
    long v = 0;

    while (s[digits] >= '0' && s[digits] <= '9') {
        if (digits >= 9)
            return -1;                  /* too long */
        v = v * 10 + (s[digits] - '0');
        digits++;
    }
    if (digits == 0)
        return -1;
    *val = (int)v;
    *end = s + digits;
    return 0;
}

static int final_state(job_state_t s)
{
    switch (s) {
    case JOB_DONE:
    case JOB_KILLED_TIMEOUT:
    case JOB_KILLED_SIGNAL:
    case JOB_CANCELLED:
        return 1;
    default:
        return 0;
    }
}

/* The allowed changes. A finished job never changes again. */
static int transition_ok(job_state_t from, job_state_t to)
{
    if (from == JOB_QUEUED)
        return to == JOB_RUNNING || to == JOB_CANCELLED;
    if (from == JOB_RUNNING)
        return to == JOB_QUEUED || final_state(to);
    return 0;
}

static void state_to_text(job_state_t st, int code, char *buf, size_t size)
{
    switch (st) {
    case JOB_QUEUED:         snprintf(buf, size, "QUEUED");                 break;
    case JOB_RUNNING:        snprintf(buf, size, "RUNNING");                break;
    case JOB_DONE:           snprintf(buf, size, "DONE %d", code);          break;
    case JOB_KILLED_TIMEOUT: snprintf(buf, size, "KILLED TIMEOUT");         break;
    case JOB_KILLED_SIGNAL:  snprintf(buf, size, "KILLED SIGNAL %d", code); break;
    case JOB_CANCELLED:      snprintf(buf, size, "CANCELLED");              break;
    default:                 snprintf(buf, size, "QUEUED");                 break;
    }
}

/* "T12-7" -> 7.  Anything else (other team, no digits, leading zero,
 * minus sign, text after the number, 0) -> -1. */
static int parse_id(const char *s)
{
    const size_t plen = strlen(JOB_ID_PREFIX);
    const char  *p, *e;
    int          v;

    if (s == NULL || strncmp(s, JOB_ID_PREFIX, plen) != 0)
        return -1;
    p = s + plen;
    if (p[0] == '0')
        return -1;
    if (parse_uint(p, &v, &e) != 0 || *e != '\0' || v < 1)
        return -1;
    return v;
}

/* ================================================================== */
/* states as text                                                     */
/* ================================================================== */

int jobs_is_final(const job_t *j)
{
    return j != NULL && final_state(j->state);
}

void jobs_state_text(const job_t *j, char *buf, size_t size)
{
    state_to_text(j->state, j->code, buf, size);
}

int jobs_parse_state(const char *t, job_state_t *st, int *code)
{
    job_state_t s;
    int         c = 0;
    const char *e;

    if (t == NULL)
        return -1;
    if (strcmp(t, "QUEUED") == 0)               s = JOB_QUEUED;
    else if (strcmp(t, "RUNNING") == 0)         s = JOB_RUNNING;
    else if (strcmp(t, "CANCELLED") == 0)       s = JOB_CANCELLED;
    else if (strcmp(t, "KILLED TIMEOUT") == 0)  s = JOB_KILLED_TIMEOUT;
    else if (strncmp(t, "DONE ", 5) == 0) {
        if (parse_uint(t + 5, &c, &e) != 0 || *e != '\0')
            return -1;
        s = JOB_DONE;
    } else if (strncmp(t, "KILLED SIGNAL ", 14) == 0) {
        if (parse_uint(t + 14, &c, &e) != 0 || *e != '\0')
            return -1;
        s = JOB_KILLED_SIGNAL;
    } else
        return -1;

    *st = s;
    *code = c;
    return 0;
}

/* ================================================================== */
/* the table                                                          */
/* ================================================================== */

int jobs_count(void)
{
    return njobs;
}

job_t *jobs_at(int i)
{
    return (i >= 0 && i < njobs) ? jobs[i] : NULL;
}

job_t *jobs_find(int num)
{
    int i;

    if (num < 1)
        return NULL;
    if (num <= njobs && jobs[num - 1]->num == num)   /* usual case */
        return jobs[num - 1];
    for (i = 0; i < njobs; i++)                      /* gaps in the ids */
        if (jobs[i]->num == num)
            return jobs[i];
    return NULL;
}

/* Adds a QUEUED job. NULL if the id exists already or the table is full. */
static job_t *add_job(int num, int timeout, int prio, const char *cmd)
{
    job_t *j;

    if (njobs >= MAX_JOBS || jobs_find(num) != NULL)
        return NULL;
    j = calloc(1, sizeof *j);
    if (j == NULL)
        return NULL;
    j->num              = num;
    j->state            = JOB_QUEUED;
    j->code             = 0;
    j->timeout          = timeout;
    j->prio             = prio;
    j->submitted        = time(NULL);
    j->worker           = -1;
    j->cancel_requested = 0;
    snprintf(j->cmd, sizeof j->cmd, "%s", cmd);
    jobs[njobs++] = j;
    return j;
}

/* ================================================================== */
/* apply: change the table from one journal line. NEVER writes the    */
/* journal. A line it does not understand is skipped.                 */
/* ================================================================== */

static void apply(const char *text)
{
    char   buf[JL];
    size_t len;

    snprintf(buf, sizeof buf, "%s", text);
    len = strlen(buf);
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r'))
        buf[--len] = '\0';

    if (strncmp(buf, "SUBMIT ", 7) == 0) {
        const char *p = buf + 7, *sp, *e, *cmd;
        char        id[32];
        size_t      n;
        int         num, timeout, prio;

        sp = strchr(p, ' ');
        if (sp == NULL)
            return;
        n = (size_t)(sp - p);
        if (n == 0 || n >= sizeof id)
            return;
        memcpy(id, p, n);
        id[n] = '\0';
        num = parse_id(id);
        if (num < 0)
            return;

        p = sp + 1;
        if (parse_uint(p, &timeout, &e) != 0 || *e != ' ')
            return;
        p = e + 1;
        if (parse_uint(p, &prio, &e) != 0 || *e != ' ')
            return;
        cmd = e + 1;

        if (timeout < 1 || prio > MAX_PRIORITY)
            return;
        if (cmd[0] == '\0' || strlen(cmd) > MAX_CMD)
            return;

        if (num >= next_num)            /* ids continue after the old ones */
            next_num = num + 1;
        add_job(num, timeout, prio, cmd);

    } else if (strncmp(buf, "STATE ", 6) == 0) {
        const char *p = buf + 6, *sp;
        char        id[32];
        size_t      n;
        job_t      *j;
        job_state_t st;
        int         code;

        sp = strchr(p, ' ');
        if (sp == NULL)
            return;
        n = (size_t)(sp - p);
        if (n == 0 || n >= sizeof id)
            return;
        memcpy(id, p, n);
        id[n] = '\0';

        j = jobs_find(parse_id(id));
        if (j == NULL)
            return;
        if (jobs_parse_state(sp + 1, &st, &code) != 0)
            return;
        if (!transition_ok(j->state, st))   /* finished jobs stay finished */
            return;

        j->state = st;
        j->code  = code;
        if (st == JOB_QUEUED)
            j->worker = -1;
    }
    /* anything else: skipped */
}

/* ================================================================== */
/* start                                                              */
/* ================================================================== */

int jobs_init(const char *journal_path)
{
    char        line[JL];
    struct stat sb;
    int         r, i;

    if (journal_path == NULL)
        journal_path = "jobs.log";

    /* the folder for the outputs */
    if (mkdir(OUT_DIR, 0755) != 0 && errno != EEXIST) {
        fprintf(stderr, "jobs: cannot create %s: %s\n", OUT_DIR, strerror(errno));
        return -1;
    }
    if (stat(OUT_DIR, &sb) != 0 || !S_ISDIR(sb.st_mode)) {
        fprintf(stderr, "jobs: %s is not a folder\n", OUT_DIR);
        return -1;
    }

    /* 1. replay: read the journal from the top, repeat every line */
    r = journal_read_open(journal_path);
    if (r >= 0) {
        while (journal_next(r, line, sizeof line) == 1)
            apply(line);
        journal_read_close(r);
    } else if (access(journal_path, F_OK) == 0) {
        fprintf(stderr, "jobs: cannot read %s\n", journal_path);
        return -1;                      /* file exists but is unreadable */
    }                                   /* else: no journal yet = empty table */

    /* 2. from now on we only add lines */
    jfd = journal_open(journal_path);
    if (jfd < 0) {
        fprintf(stderr, "jobs: cannot open %s for writing\n", journal_path);
        return -1;
    }

    /* 3. every RUNNING job goes back to QUEUED (written in the journal).
     *    server.c already holds table_lock here: do NOT lock it again,
     *    a second lock of the same mutex would hang the server forever. */
    for (i = 0; i < njobs; i++) {
        if (jobs[i]->state == JOB_RUNNING &&
            jobs_set_state(jobs[i], JOB_QUEUED, 0) != 0) {
            fprintf(stderr, "jobs: cannot write %s\n", journal_path);
            return -1;
        }
    }

    /* next_num is already max(id seen) + 1: ids are never used twice */
    return 0;
}

/* ================================================================== */
/* changes (caller holds table_lock)                                  */
/* ================================================================== */

job_t *jobs_submit(int timeout, int prio, const char *cmd)
{
    char line[JL];
    int  num, n;

    if (timeout < 1 || timeout > MAX_TIMEOUT)
        return NULL;
    if (prio < 0 || prio > MAX_PRIORITY)
        return NULL;
    if (cmd == NULL || cmd[0] == '\0' || strchr(cmd, '\n') != NULL)
        return NULL;
    if (strlen(cmd) > MAX_CMD)
        return NULL;
    if (njobs >= MAX_JOBS || next_num > 999999999 || jfd < 0)
        return NULL;

    /* The number is used up even if the write fails below:
     * an id is never issued twice. */
    num = next_num++;

    n = snprintf(line, sizeof line, "SUBMIT " JOB_ID_PREFIX "%d %d %d %s",
                 num, timeout, prio, cmd);
    if (n < 0 || (size_t)n >= sizeof line)
        return NULL;

    if (journal_append(jfd, line) != 0)     /* FIRST: on the disk        */
        return NULL;
    apply(line);                            /* THEN: change the table    */
    return jobs_find(num);                  /* LAST: caller sends the id */
}

int jobs_set_state(job_t *j, job_state_t st, int code)
{
    char text[48];
    char line[JL];

    if (j == NULL || !transition_ok(j->state, st) || jfd < 0)
        return -1;                          /* nothing written, nothing changed */
    if (st != JOB_DONE && st != JOB_KILLED_SIGNAL)
        code = 0;

    state_to_text(st, code, text, sizeof text);
    snprintf(line, sizeof line, "STATE " JOB_ID_PREFIX "%d %s", j->num, text);

    if (journal_append(jfd, line) != 0)     /* FIRST: on the disk, or no change at all */
        return -1;
    apply(line);                            /* THEN: change the table */
    return 0;                               /* LAST: the caller answers */
}

/* ================================================================== */
/* output files: out/T12-<n>  (no lock needed)                        */
/* ================================================================== */

static void output_path(int num, char *buf, size_t size)
{
    snprintf(buf, size, OUT_DIR "/" JOB_ID_PREFIX "%d", num);
}

int jobs_save_output(int num, const char *data, size_t n)
{
    char   path[300], tmp[310];
    size_t done = 0;
    int    fd, dfd;

    if (num < 1 || (data == NULL && n > 0))
        return -1;
    if (n > MAX_OUTPUT)
        n = MAX_OUTPUT;                 /* the documented limit */

    output_path(num, path, sizeof path);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);

    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        return -1;

    while (done < n) {
        ssize_t w = write(fd, data + done, n - done);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            unlink(tmp);
            return -1;
        }
        done += (size_t)w;
    }
    if (fsync(fd) != 0) {               /* on the disk, not only in the page cache */
        close(fd);
        unlink(tmp);
        return -1;
    }
    if (close(fd) != 0) {
        unlink(tmp);
        return -1;
    }
    /* A half-written file never has the real name: one step */
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    dfd = open(OUT_DIR, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) {                     /* make the new name safe too (best effort) */
        fsync(dfd);
        close(dfd);
    }
    return 0;
}

char *jobs_load_output(int num, size_t *n)
{
    char        path[300];
    struct stat sb;
    char       *buf;
    size_t      size, got = 0;
    int         fd;

    if (n != NULL)
        *n = 0;
    if (num < 1 || n == NULL)
        return NULL;

    output_path(num, path, sizeof path);
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return NULL;                    /* no file = no output */
    if (fstat(fd, &sb) != 0) {
        close(fd);
        return NULL;
    }
    size = (size_t)sb.st_size;
    if (size > MAX_OUTPUT)
        size = MAX_OUTPUT;

    buf = malloc(size + 1);
    if (buf == NULL) {
        close(fd);
        return NULL;
    }
    while (got < size) {
        ssize_t r = read(fd, buf + got, size - got);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            free(buf);
            close(fd);
            return NULL;
        }
        if (r == 0)
            break;
        got += (size_t)r;
    }
    close(fd);
    *n = got;
    return buf;
}
