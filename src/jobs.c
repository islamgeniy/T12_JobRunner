/*
 * jobs.c - the job table, the job states and the journal (Part 2).
 *
 * Team 12, SOC 3010 Operating Systems, Inha University in Tashkent.
 * Component: Durability and recovery.  Owner: Abdulloh.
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
 *   3. The caller answers the client only AFTER set_state()/job_submit()
 *      returned JOB_OK.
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

#define JL 4096                         /* size of a line buffer (journal max 4095 + 1) */

pthread_mutex_t table_lock    = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t  table_changed = PTHREAD_COND_INITIALIZER;

static job_t *jobs[MAX_JOBS];           /* every job is its own malloc: a job_t *
                                           never moves while the server runs   */
static int  njobs    = 0;
static int  next_num = 1;               /* the next id to give out             */
static int  jfd      = -1;              /* journal, open for adding lines      */
static char out_path_dir[256] = "out";

static int  recovered_total   = 0;
static int  recovered_requeued = 0;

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

static int final_state(state_t s)
{
    switch (s) {
    case DONE:
    case KILLED_TIMEOUT:
    case KILLED_SIGNAL:
    case CANCELLED:
        return 1;
    default:
        return 0;
    }
}

/* The allowed changes. A finished job never changes again. */
static int transition_ok(state_t from, state_t to)
{
    if (from == QUEUED)
        return to == RUNNING || to == CANCELLED;
    if (from == RUNNING)
        return to == QUEUED || final_state(to);
    return 0;
}

static void state_to_text(state_t st, int code, char *buf, size_t size)
{
    switch (st) {
    case QUEUED:         snprintf(buf, size, "QUEUED");                 break;
    case RUNNING:        snprintf(buf, size, "RUNNING");                break;
    case DONE:           snprintf(buf, size, "DONE %d", code);          break;
    case KILLED_TIMEOUT: snprintf(buf, size, "KILLED TIMEOUT");         break;
    case KILLED_SIGNAL:  snprintf(buf, size, "KILLED SIGNAL %d", code); break;
    case CANCELLED:      snprintf(buf, size, "CANCELLED");              break;
    default:             snprintf(buf, size, "QUEUED");                 break;
    }
}

/* ================================================================== */
/* ids and states as text                                             */
/* ================================================================== */

void job_id_text(int num, char *buf, size_t size)
{
    snprintf(buf, size, TEAM_PREFIX "%d", num);
}

/* "T12-7" -> 7.  Anything else (other team, no digits, leading zero,
 * minus sign, text after the number, 0) -> -1. */
int job_parse_id(const char *s)
{
    const size_t plen = strlen(TEAM_PREFIX);
    const char  *p, *e;
    int          v;

    if (s == NULL || strncmp(s, TEAM_PREFIX, plen) != 0)
        return -1;
    p = s + plen;
    if (p[0] == '0')
        return -1;
    if (parse_uint(p, &v, &e) != 0 || *e != '\0' || v < 1)
        return -1;
    return v;
}

int job_is_final(const job_t *j)
{
    return j != NULL && final_state(j->state);
}

void job_state_text(const job_t *j, char *buf, size_t size)
{
    state_to_text(j->state, j->code, buf, size);
}

int job_parse_state(const char *t, state_t *st, int *code)
{
    state_t     s;
    int         c = 0;
    const char *e;

    if (t == NULL)
        return -1;
    if (strcmp(t, "QUEUED") == 0)               s = QUEUED;
    else if (strcmp(t, "RUNNING") == 0)         s = RUNNING;
    else if (strcmp(t, "CANCELLED") == 0)       s = CANCELLED;
    else if (strcmp(t, "KILLED TIMEOUT") == 0)  s = KILLED_TIMEOUT;
    else if (strncmp(t, "DONE ", 5) == 0) {
        if (parse_uint(t + 5, &c, &e) != 0 || *e != '\0')
            return -1;
        s = DONE;
    } else if (strncmp(t, "KILLED SIGNAL ", 14) == 0) {
        if (parse_uint(t + 14, &c, &e) != 0 || *e != '\0')
            return -1;
        s = KILLED_SIGNAL;
    } else
        return -1;

    *st = s;
    *code = c;
    return 0;
}

/* ================================================================== */
/* the table                                                          */
/* ================================================================== */

int job_count(void)
{
    return njobs;
}

job_t *job_at(int i)
{
    return (i >= 0 && i < njobs) ? jobs[i] : NULL;
}

job_t *job_find(int num)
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

job_t *job_find_id(const char *id)
{
    return job_find(job_parse_id(id));
}

/* Adds a QUEUED job. NULL if the id exists already or the table is full. */
static job_t *add_job(int num, int timeout, int prio, const char *cmd)
{
    job_t *j;

    if (njobs >= MAX_JOBS || job_find(num) != NULL)
        return NULL;
    j = calloc(1, sizeof *j);
    if (j == NULL)
        return NULL;
    j->num       = num;
    j->state     = QUEUED;
    j->code      = 0;
    j->timeout   = timeout;
    j->prio      = prio;
    j->submitted = time(NULL);
    j->worker    = -1;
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
        num = job_parse_id(id);
        if (num < 0)
            return;

        p = sp + 1;
        if (parse_uint(p, &timeout, &e) != 0 || *e != ' ')
            return;
        p = e + 1;
        if (parse_uint(p, &prio, &e) != 0 || *e != ' ')
            return;
        cmd = e + 1;

        if (timeout < 1 || prio > 9)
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
        state_t     st;
        int         code;

        sp = strchr(p, ' ');
        if (sp == NULL)
            return;
        n = (size_t)(sp - p);
        if (n == 0 || n >= sizeof id)
            return;
        memcpy(id, p, n);
        id[n] = '\0';

        j = job_find(job_parse_id(id));
        if (j == NULL)
            return;
        if (job_parse_state(sp + 1, &st, &code) != 0)
            return;
        if (!transition_ok(j->state, st))   /* finished jobs stay finished */
            return;

        j->state = st;
        j->code  = code;
        if (st == QUEUED)
            j->worker = -1;
    }
    /* anything else: skipped */
}

/* ================================================================== */
/* start                                                              */
/* ================================================================== */

int jobs_init(const char *journal_path, const char *out_dir)
{
    char        line[JL];
    struct stat sb;
    int         r, i;

    if (journal_path == NULL)
        journal_path = "jobs.log";
    if (out_dir != NULL)
        snprintf(out_path_dir, sizeof out_path_dir, "%s", out_dir);

    /* the folder for the outputs */
    if (mkdir(out_path_dir, 0755) != 0 && errno != EEXIST) {
        fprintf(stderr, "jobs: cannot create %s: %s\n",
                out_path_dir, strerror(errno));
        return -1;
    }
    if (stat(out_path_dir, &sb) != 0 || !S_ISDIR(sb.st_mode)) {
        fprintf(stderr, "jobs: %s is not a folder\n", out_path_dir);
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

    recovered_total = njobs;

    /* 2. from now on we only add lines */
    jfd = journal_open(journal_path);
    if (jfd < 0) {
        fprintf(stderr, "jobs: cannot open %s for writing\n", journal_path);
        return -1;
    }

    /* 3. every RUNNING job goes back to QUEUED (written in the journal) */
    pthread_mutex_lock(&table_lock);
    for (i = 0; i < njobs; i++) {
        if (jobs[i]->state == RUNNING) {
            if (set_state(jobs[i], QUEUED, 0) != JOB_OK) {
                pthread_mutex_unlock(&table_lock);
                fprintf(stderr, "jobs: cannot write %s\n", journal_path);
                return -1;
            }
            recovered_requeued++;
        }
    }
    pthread_mutex_unlock(&table_lock);

    /* next_num is already max(id seen) + 1: ids are never used twice */
    return 0;
}

void jobs_close(void)
{
    if (jfd >= 0) {
        close(jfd);
        jfd = -1;
    }
}

void jobs_recovered(int *total, int *requeued)
{
    if (total)
        *total = recovered_total;
    if (requeued)
        *requeued = recovered_requeued;
}

/* ================================================================== */
/* changes (caller holds table_lock)                                  */
/* ================================================================== */

int job_submit(int timeout, int prio, const char *cmd, job_t **out)
{
    char   line[JL];
    int    num, n;
    job_t *j;

    if (timeout < 1 || timeout > JOB_MAX_TIMEOUT)
        return JOB_ERR_TIMEOUT;
    if (prio < 0 || prio > 9)
        return JOB_ERR_PRIO;
    if (cmd == NULL || cmd[0] == '\0' || strchr(cmd, '\n') != NULL)
        return JOB_ERR_BADCMD;
    if (strlen(cmd) > MAX_CMD)
        return JOB_ERR_TOOLONG;
    if (njobs >= MAX_JOBS || next_num > 999999999)
        return JOB_ERR_FULL;
    if (jfd < 0)
        return JOB_ERR_JOURNAL;

    /* The number is used up even if the write fails below:
     * an id is never issued twice. */
    num = next_num++;

    n = snprintf(line, sizeof line, "SUBMIT " TEAM_PREFIX "%d %d %d %s",
                 num, timeout, prio, cmd);
    if (n < 0 || (size_t)n >= sizeof line)
        return JOB_ERR_TOOLONG;

    if (journal_append(jfd, line) != 0)     /* FIRST: on the disk        */
        return JOB_ERR_JOURNAL;
    apply(line);                            /* THEN: change the table    */

    j = job_find(num);
    if (j == NULL)
        return JOB_ERR_FULL;                /* cannot happen: checked above */
    pthread_cond_broadcast(&table_changed);
    if (out)
        *out = j;
    return JOB_OK;                          /* LAST: caller sends the id */
}

int set_state(job_t *j, state_t st, int code)
{
    char text[48];
    char line[JL];

    if (j == NULL || !transition_ok(j->state, st))
        return JOB_ERR_STATE;
    if (st != DONE && st != KILLED_SIGNAL)
        code = 0;
    if (jfd < 0)
        return JOB_ERR_JOURNAL;

    state_to_text(st, code, text, sizeof text);
    snprintf(line, sizeof line, "STATE " TEAM_PREFIX "%d %s", j->num, text);

    if (journal_append(jfd, line) != 0)     /* FIRST: on the disk, or no change at all */
        return JOB_ERR_JOURNAL;
    apply(line);                            /* THEN: change the table */
    pthread_cond_broadcast(&table_changed);
    return JOB_OK;                          /* LAST: the caller answers */
}

int job_start(job_t *j, int worker)
{
    int r;

    if (j == NULL || j->state != QUEUED)
        return JOB_ERR_STATE;
    r = set_state(j, RUNNING, 0);
    if (r == JOB_OK)
        j->worker = worker;
    return r;
}

int job_finish(job_t *j, state_t st, int code, const char *out, size_t n)
{
    if (j == NULL || j->state != RUNNING || !final_state(st))
        return JOB_ERR_STATE;
    if (job_output_save(j->num, out, n) != 0)   /* output FIRST ...        */
        return JOB_ERR_IO;
    return set_state(j, st, code);              /* ... then "finished"     */
}

int job_cancel(job_t *j)
{
    int r;

    if (j == NULL)
        return JOB_ERR_STATE;
    if (j->state == QUEUED) {
        r = set_state(j, CANCELLED, 0);
        return r == JOB_OK ? JOB_CANCEL_NOW : r;
    }
    if (j->state == RUNNING)
        return JOB_CANCEL_ASK_WORKER;
    return JOB_CANCEL_TOO_LATE;
}

int jobs_requeue_worker(int worker)
{
    int i, count = 0, failed = 0;

    for (i = 0; i < njobs; i++) {
        if (jobs[i]->state == RUNNING && jobs[i]->worker == worker) {
            if (set_state(jobs[i], QUEUED, 0) == JOB_OK)
                count++;
            else
                failed = 1;
        }
    }
    return failed ? -1 : count;
}

/* ================================================================== */
/* output files: out/T12-<n>                                          */
/* ================================================================== */

static void output_path(int num, char *buf, size_t size)
{
    snprintf(buf, size, "%s/" TEAM_PREFIX "%d", out_path_dir, num);
}

int job_output_save(int num, const char *data, size_t n)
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
    dfd = open(out_path_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) {                     /* make the new name safe too (best effort) */
        fsync(dfd);
        close(dfd);
    }
    return 0;
}

int job_output_read(int num, char **data, size_t *n)
{
    char        path[300];
    struct stat sb;
    char       *buf;
    size_t      size, got = 0;
    int         fd;

    if (num < 1 || data == NULL || n == NULL)
        return -1;
    *data = NULL;
    *n = 0;

    output_path(num, path, sizeof path);
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno != ENOENT)
            return -1;
        buf = malloc(1);                /* no file = no output */
        if (buf == NULL)
            return -1;
        *data = buf;
        return 0;
    }
    if (fstat(fd, &sb) != 0) {
        close(fd);
        return -1;
    }
    size = (size_t)sb.st_size;
    if (size > MAX_OUTPUT)
        size = MAX_OUTPUT;

    buf = malloc(size + 1);
    if (buf == NULL) {
        close(fd);
        return -1;
    }
    while (got < size) {
        ssize_t r = read(fd, buf + got, size - got);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            free(buf);
            close(fd);
            return -1;
        }
        if (r == 0)
            break;
        got += (size_t)r;
    }
    close(fd);
    *data = buf;
    *n = got;
    return 0;
}

/* ================================================================== */
/* error text for the protocol                                        */
/* ================================================================== */

const char *jobs_err_reply(int err)
{
    switch (err) {
    case JOB_ERR_TIMEOUT: return "ERR bad timeout";
    case JOB_ERR_PRIO:    return "ERR bad priority";
    case JOB_ERR_TOOLONG: return "ERR command too long";
    case JOB_ERR_BADCMD:  return "ERR bad request";
    case JOB_ERR_STATE:   return "ERR bad request";
    case JOB_ERR_FULL:    return "ERR table full";
    case JOB_ERR_JOURNAL: return "ERR journal";
    case JOB_ERR_IO:      return "ERR journal";
    default:              return "ERR journal";
    }
}
