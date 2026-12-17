/*
 * server.c — the job runner server. Owner: Islam.
 * Design: docs/server.md. Format: docs/protocol.md.   ./server <port>
 *
 * Threads (Slides 16-19):
 *   main        replay jobs.log, listen, accept(); a detached thread per connection
 *   connection  first line "HELLO K" = worker session until it leaves;
 *               anything else = one client request, one reply, close
 *   dispatcher  waits for a QUEUED job and a free worker slot,
 *               journals RUNNING, sends RUN
 *
 * table_lock protects the job table, workers[] and every write to a worker.
 * Never talk to a CLIENT while holding it ("a lock protects data, not time").
 * A job_t * is valid only under the lock: after a cond wait, find it again.
 */
#include "server.h"
#include "protocol.h"
#include "jobs.h"
#include "scheduler.h"
#include "net.h"                /* server_listen(): SO_REUSEADDR, bind, listen */

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static pthread_mutex_t table_lock    = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  table_changed = PTHREAD_COND_INITIALIZER;  /* "look again" */

static worker_t workers[MAX_WORKERS];
static int      next_worker_id = 1;

/* ------------------------------------------------------------------ */
/* Small helpers                                                      */
/* ------------------------------------------------------------------ */

void log_event(const char *fmt, ...)
{
    va_list ap;

    flockfile(stdout);                  /* whole line, even with many threads */
    fputs("server: ", stdout);
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    fputc('\n', stdout);
    fflush(stdout);                     /* visible at once, even redirected */
    funlockfile(stdout);
}

/* "T12-7" -> 7; -1 if not one of our ids. */
static int parse_job_id(const char *id)
{
    size_t prefix_len = strlen(JOB_ID_PREFIX);
    long num;

    if (strncmp(id, JOB_ID_PREFIX, prefix_len) != 0 || !isdigit((unsigned char)id[prefix_len]))
        return -1;
    if (parse_long(id + prefix_len, 1, INT_MAX, &num) != 0)
        return -1;
    return (int)num;
}

/* Absolute "now + seconds" for pthread_cond_timedwait(). */
static struct timespec deadline_after(int seconds)
{
    struct timespec ts;

    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += seconds;
    return ts;
}

/* Under table_lock: sleep (lock released) until table_changed or timeout. */
static void wait_for_change(int seconds)
{
    struct timespec until = deadline_after(seconds);

    pthread_cond_timedwait(&table_changed, &table_lock, &until);
}

/* read() gives up after `seconds` (0 = never). */
static void set_recv_timeout(int fd, int seconds)
{
    struct timeval tv = { seconds, 0 };

    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
}

/* Under table_lock, so RUN and CANCEL from two threads never mix. */
static int send_to_worker(worker_t *w, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

static int send_to_worker(worker_t *w, const char *fmt, ...)
{
    char line[MAX_LINE];
    va_list ap;
    int len;

    if (!w->in_use)
        return -1;
    va_start(ap, fmt);
    len = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (len < 0 || len >= (int)sizeof line)
        return -1;
    return send_line(w->fd, "%s", line);
}

/* Least busy worker with a free slot, or NULL. */
static worker_t *least_busy_free_worker(void)
{
    worker_t *best = NULL;

    for (int i = 0; i < MAX_WORKERS; i++) {
        worker_t *w = &workers[i];
        if (w->in_use && w->busy < w->k && (best == NULL || w->busy < best->busy))
            best = w;
    }
    return best;
}

static int slot_of(const worker_t *w)
{
    return (int)(w - workers);
}

/* ------------------------------------------------------------------ */
/* Signals                                                            */
/* ------------------------------------------------------------------ */

/* SIGTERM / SIGINT: async-signal-safe only (Slide 3: write, _exit, flag).
 * The journal is already on disk and SO_REUSEADDR lets a new server
 * start at once. */
static void on_termination_signal(int sig)
{
    static const char msg[] = "server: shutting down\n";
    ssize_t ignored;

    (void)sig;
    ignored = write(STDOUT_FILENO, msg, sizeof msg - 1);
    (void)ignored;
    _exit(0);
}

static void install_signal_handlers(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_termination_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    ignore_sigpipe();                   /* dead peer: EPIPE, not death */
}

/* ------------------------------------------------------------------ */
/* Client requests: one line in, one reply out                        */
/* ------------------------------------------------------------------ */

static void reply_unknown(int fd, const char *id)
{
    send_line(fd, "UNKNOWN %.64s UNKNOWN", id);
}

/* Journal + add a job. Its number, or 0 if the journal failed (no change). */
static int add_job(int timeout, int prio, const char *cmd)
{
    job_t *j;
    int num = 0;

    pthread_mutex_lock(&table_lock);
    j = jobs_submit(timeout, prio, cmd);            /* journal line FIRST */
    if (j != NULL) {
        num = j->num;
        pthread_cond_broadcast(&table_changed);     /* wake the dispatcher */
    }
    pthread_mutex_unlock(&table_lock);
    return num;
}

/* SUBMIT <timeout> <priority> <command...> */
static void do_submit(int fd, char *args)
{
    char *prio_text = cut_word(args);
    char *cmd = prio_text != NULL ? cut_word(prio_text) : NULL;
    long timeout, prio;
    int num;

    if (cmd == NULL || *cmd == '\0') {
        send_line(fd, "ERR bad request");
        return;
    }
    if (parse_long(args, 1, MAX_TIMEOUT, &timeout) != 0) {
        send_line(fd, "ERR bad timeout");
        return;
    }
    if (parse_long(prio_text, 0, MAX_PRIORITY, &prio) != 0) {
        send_line(fd, "ERR bad priority");
        return;
    }
    if (strlen(cmd) > MAX_CMD) {
        send_line(fd, "ERR command too long");
        return;
    }

    num = add_job((int)timeout, (int)prio, cmd);
    if (num == 0) {
        send_line(fd, "ERR journal");
        return;
    }
    log_event("job %s%d accepted: %s", JOB_ID_PREFIX, num, cmd);
    send_line(fd, "OK %s%d", JOB_ID_PREFIX, num);   /* answer LAST */
}

/* STATUS <id> */
static void do_status(int fd, const char *id)
{
    int num = parse_job_id(id);
    char state[64];
    job_t *j;
    int found;

    pthread_mutex_lock(&table_lock);
    j = num > 0 ? jobs_find(num) : NULL;
    found = j != NULL;
    if (found)
        jobs_state_text(j, state, sizeof state);
    pthread_mutex_unlock(&table_lock);

    if (found)
        send_line(fd, "OK %s%d %s", JOB_ID_PREFIX, num, state);
    else
        reply_unknown(fd, id);
}

typedef enum {
    CANCEL_DONE,                /* the job is CANCELLED now               */
    CANCEL_TOO_LATE,            /* it had already finished                */
    CANCEL_NO_SUCH_JOB,
    CANCEL_JOURNAL_FAILED
} cancel_result_t;

/* Under table_lock. */
static cancel_result_t mark_cancelled(job_t *j)
{
    return jobs_set_state(j, JOB_CANCELLED, 0) == 0 ? CANCEL_DONE : CANCEL_JOURNAL_FAILED;
}

/* RUNNING job: the worker kills the group and sends REPORT (protocol.md §4.2).
 * Wait for it at most CANCEL_WAIT_SEC. Under table_lock. */
static cancel_result_t cancel_running_job(job_t *j)
{
    int num = j->num;
    struct timespec until = deadline_after(CANCEL_WAIT_SEC);

    j->cancel_requested = 1;
    if (j->worker >= 0)
        send_to_worker(&workers[j->worker], "CANCEL %s%d", JOB_ID_PREFIX, num);

    /* find again after every wait */
    while ((j = jobs_find(num)) != NULL && !jobs_is_final(j))
        if (pthread_cond_timedwait(&table_changed, &table_lock, &until) == ETIMEDOUT)
            break;

    if (j == NULL)
        return CANCEL_NO_SUCH_JOB;
    if (jobs_is_final(j))       /* may have finished just before the kill */
        return j->state == JOB_CANCELLED ? CANCEL_DONE : CANCEL_TOO_LATE;

    log_event("job %s%d: no REPORT within %d s, marked CANCELLED",
              JOB_ID_PREFIX, num, CANCEL_WAIT_SEC);
    return mark_cancelled(j);
}

static cancel_result_t cancel_job(int num)
{
    cancel_result_t result;
    job_t *j;

    pthread_mutex_lock(&table_lock);
    j = num > 0 ? jobs_find(num) : NULL;
    if (j == NULL)
        result = CANCEL_NO_SUCH_JOB;
    else if (jobs_is_final(j))
        result = CANCEL_TOO_LATE;
    else if (j->state == JOB_QUEUED)
        result = mark_cancelled(j);     /* not started: no worker */
    else
        result = cancel_running_job(j);
    pthread_mutex_unlock(&table_lock);
    return result;
}

/* CANCEL <id> */
static void do_cancel(int fd, const char *id)
{
    int num = parse_job_id(id);

    switch (cancel_job(num)) {
    case CANCEL_DONE:
        log_event("job %s%d cancelled", JOB_ID_PREFIX, num);
        send_line(fd, "OK %s%d CANCELLED", JOB_ID_PREFIX, num);
        break;
    case CANCEL_TOO_LATE:
        send_line(fd, "NO %s%d ALREADY FINISHED", JOB_ID_PREFIX, num);
        break;
    case CANCEL_NO_SUCH_JOB:
        reply_unknown(fd, id);
        break;
    case CANCEL_JOURNAL_FAILED:
        send_line(fd, "ERR journal");
        break;
    }
}

/* FETCH <id>: "OK <nbytes>", then nbytes of output. */
static void do_fetch(int fd, const char *id)
{
    int num = parse_job_id(id);
    int found, finished = 0;
    size_t len = 0;
    char *output;
    job_t *j;

    pthread_mutex_lock(&table_lock);
    j = num > 0 ? jobs_find(num) : NULL;
    found = j != NULL;
    if (found)
        finished = jobs_is_final(j);
    pthread_mutex_unlock(&table_lock);

    if (!found) {
        reply_unknown(fd, id);
        return;
    }
    if (!finished) {
        send_line(fd, "NO %s%d NOT FINISHED", JOB_ID_PREFIX, num);
        return;
    }

    /* a final job's output never changes: read without the lock */
    output = jobs_load_output(num, &len);
    if (output == NULL)
        len = 0;                        /* e.g. cancelled before it ran */
    if (send_line(fd, "OK %zu", len) == 0 && len > 0)
        send_all(fd, output, len);
    free(output);
}

static void handle_client_request(int fd, char *line)
{
    char *args = cut_word(line);        /* line = verb, args = rest */

    if (args == NULL)
        args = "";

    if (strcmp(line, "SUBMIT") == 0)       do_submit(fd, args);
    else if (strcmp(line, "STATUS") == 0)  do_status(fd, args);
    else if (strcmp(line, "CANCEL") == 0)  do_cancel(fd, args);
    else if (strcmp(line, "FETCH") == 0)   do_fetch(fd, args);
    else                                   send_line(fd, "ERR bad request");
}

/* ------------------------------------------------------------------ */
/* Workers                                                            */
/* ------------------------------------------------------------------ */

typedef struct {
    char        *id;            /* "T12-7", points into the line      */
    char        *state_text;    /* "DONE 0", "KILLED SIGNAL 9", ...   */
    job_state_t  state;
    int          code;
    char        *output;        /* malloc'd, len bytes                */
    size_t       len;
} report_t;

/* "<id> <nbytes> <state...>" + nbytes of output. 0, or -1 = bad worker. */
static int read_report(int fd, char *args, report_t *r)
{
    char *nbytes_text = cut_word(args);
    long nbytes;

    r->id = args;
    r->state_text = nbytes_text != NULL ? cut_word(nbytes_text) : NULL;
    if (r->state_text == NULL)
        return -1;
    if (parse_long(nbytes_text, 0, MAX_OUTPUT, &nbytes) != 0)
        return -1;
    if (jobs_parse_state(r->state_text, &r->state, &r->code) != 0)
        return -1;

    r->len = (size_t)nbytes;
    r->output = malloc(r->len > 0 ? r->len : 1);
    if (r->output == NULL)
        return -1;
    if (recv_bytes(fd, r->output, r->len) != 0) {
        free(r->output);
        return -1;
    }
    return 0;
}

static int job_is_running_on(int num, int slot)
{
    job_t *j;
    int result;

    pthread_mutex_lock(&table_lock);
    j = num > 0 ? jobs_find(num) : NULL;
    result = j != NULL && j->worker == slot;
    pthread_mutex_unlock(&table_lock);
    return result;
}

/* Free the worker slot and journal the final state. */
static void finish_job(worker_t *w, int num, const report_t *r)
{
    job_t *j;

    pthread_mutex_lock(&table_lock);
    j = jobs_find(num);
    if (j != NULL && j->worker == slot_of(w)) {
        j->worker = -1;
        w->busy--;
        /* already final (cancel timed out): keep the state, §4.2 */
        if (j->state == JOB_RUNNING) {
            if (jobs_set_state(j, r->state, r->code) == 0)
                log_event("job %s finished: %s", r->id, r->state_text);
            else
                log_event("job %s: journal write failed", r->id);
        }
        pthread_cond_broadcast(&table_changed);
    }
    pthread_mutex_unlock(&table_lock);
}

/* REPORT <id> <nbytes> <state...> + output. 0, or -1 = drop the worker. */
static int do_report(worker_t *w, char *args)
{
    report_t r;
    int num;

    if (read_report(w->fd, args, &r) != 0)
        return -1;
    num = parse_job_id(r.id);

    if (!job_is_running_on(num, slot_of(w))) {
        log_event("worker %d: REPORT for %s ignored (not its job)", w->id, r.id);
    } else {
        /* output to out/<id> BEFORE the final STATE line (Details 2 §2),
         * without the lock */
        if (jobs_save_output(num, r.output, r.len) != 0)
            log_event("job %s: cannot save output", r.id);
        finish_job(w, num, &r);
    }
    free(r.output);
    return 0;
}

/* Free workers[] slot for a new worker; NULL if full. */
static worker_t *register_worker(int fd, int k)
{
    worker_t *w = NULL;

    pthread_mutex_lock(&table_lock);
    for (int i = 0; i < MAX_WORKERS && w == NULL; i++)
        if (!workers[i].in_use)
            w = &workers[i];
    if (w != NULL) {
        w->in_use = 1;
        w->fd = fd;
        w->id = next_worker_id++;
        w->k = k;
        w->busy = 0;
        pthread_cond_broadcast(&table_changed);     /* new slots */
    }
    pthread_mutex_unlock(&table_lock);
    return w;
}

/* Worker left: its RUNNING jobs -> CANCELLED if a cancel was pending,
 * else back to QUEUED (protocol.md §3). Under table_lock. */
static void release_jobs_of(int slot)
{
    for (int i = 0; i < jobs_count(); i++) {
        job_t *j = jobs_at(i);

        if (j->worker != slot)
            continue;
        j->worker = -1;
        if (j->state != JOB_RUNNING)
            continue;
        if (j->cancel_requested) {
            jobs_set_state(j, JOB_CANCELLED, 0);
        } else {
            jobs_set_state(j, JOB_QUEUED, 0);
            log_event("job %s%d requeued", JOB_ID_PREFIX, j->num);
        }
    }
}

/* Worker connection ended (BYE, EOF, error, bad message). */
static void unregister_worker(worker_t *w)
{
    int id = w->id;

    pthread_mutex_lock(&table_lock);
    release_jobs_of(slot_of(w));
    close(w->fd);
    w->in_use = 0;
    pthread_cond_broadcast(&table_changed);
    pthread_mutex_unlock(&table_lock);
    log_event("worker %d disconnected", id);
}

/* REPORT / BYE until the worker leaves. Only this thread reads its socket. */
static void serve_worker(worker_t *w)
{
    char line[MAX_LINE];

    while (recv_line(w->fd, line, sizeof line) == 1) {
        char *args = cut_word(line);

        if (strcmp(line, "BYE") == 0)
            return;
        if (strcmp(line, "REPORT") == 0 && args != NULL) {
            if (do_report(w, args) != 0) {
                log_event("worker %d: bad REPORT, dropping it", w->id);
                return;
            }
        } else {
            log_event("worker %d: unknown message ignored", w->id);
        }
    }
}

/* First line was "HELLO <K>": serve the worker until it leaves. */
static void run_worker_session(int fd, const char *k_text)
{
    worker_t *w;
    long k;

    if (parse_long(k_text, 1, MAX_K, &k) != 0) {
        close(fd);
        return;
    }
    w = register_worker(fd, (int)k);
    if (w == NULL) {
        log_event("too many workers, connection refused");
        close(fd);
        return;
    }
    log_event("worker %d connected, K=%ld", w->id, k);
    set_recv_timeout(fd, 0);            /* a worker may be silent for hours */

    serve_worker(w);
    unregister_worker(w);
}

/* ------------------------------------------------------------------ */
/* Threads                                                            */
/* ------------------------------------------------------------------ */

static void *connection_thread(void *arg)
{
    int fd = (int)(intptr_t)arg;
    char line[MAX_LINE];
    char *args;

    set_recv_timeout(fd, CLIENT_IDLE_SEC);   /* a silent nc does not stay forever */
    if (recv_line(fd, line, sizeof line) != 1) {
        close(fd);                           /* closed, timeout, or too long */
        return NULL;
    }
    if (strncmp(line, "HELLO ", 6) == 0) {
        args = cut_word(line);
        run_worker_session(fd, args);        /* closes fd itself */
    } else {
        handle_client_request(fd, line);
        close(fd);
    }
    return NULL;
}

/* Under table_lock: mark j RUNNING on w, send RUN. 0, or -1 = journal failed. */
static int dispatch(job_t *j, worker_t *w)
{
    if (jobs_set_state(j, JOB_RUNNING, 0) != 0)     /* journal FIRST */
        return -1;
    j->worker = slot_of(w);
    j->cancel_requested = 0;
    w->busy++;

    /* if the send fails, the worker's thread sees EOF and requeues the job */
    send_to_worker(w, "RUN %s%d %d %s", JOB_ID_PREFIX, j->num, j->timeout, j->cmd);
    log_event("job %s%d sent to worker %d (busy %d/%d)",
              JOB_ID_PREFIX, j->num, w->id, w->busy, w->k);
    return 0;
}

/* scheduler.c decides WHICH job; this thread decides WHEN. */
static void *dispatcher_thread(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&table_lock);
    for (;;) {
        worker_t *w = least_busy_free_worker();
        job_t *j = w != NULL ? sched_next(time(NULL)) : NULL;

        if (j == NULL) {
            wait_for_change(DISPATCH_TICK_SEC);    /* timed: aging needs time */
        } else if (dispatch(j, w) != 0) {
            log_event("job %s%d: journal write failed, will retry", JOB_ID_PREFIX, j->num);
            wait_for_change(DISPATCH_TICK_SEC);
        }
    }
    return NULL;
}

static int start_detached_thread(void *(*body)(void *), void *arg)
{
    pthread_t tid;

    if (pthread_create(&tid, NULL, body, arg) != 0)
        return -1;
    pthread_detach(tid);
    return 0;
}

/* ------------------------------------------------------------------ */
/* main                                                               */
/* ------------------------------------------------------------------ */

/* Rebuild the table from jobs.log BEFORE listening (Details 2 §2). */
static int load_job_table(void)
{
    int rc;

    pthread_mutex_lock(&table_lock);
    rc = jobs_init("jobs.log");
    pthread_mutex_unlock(&table_lock);
    return rc;
}

static void accept_forever(int listen_fd)
{
    for (;;) {
        int fd = accept(listen_fd, NULL, NULL);

        if (fd < 0) {
            if (errno != EINTR && errno != ECONNABORTED) {
                perror("accept");       /* e.g. EMFILE: keep serving */
                usleep(100000);         /* no 100% CPU spin */
            }
            continue;
        }
        if (start_detached_thread(connection_thread, (void *)(intptr_t)fd) != 0) {
            perror("pthread_create");
            close(fd);
        }
    }
}

int main(int argc, char **argv)
{
    long port;
    int listen_fd;

    if (argc != 2 || parse_long(argv[1], 1, 65535, &port) != 0) {
        fprintf(stderr, "usage: server <port>\n");
        return 2;
    }
    install_signal_handlers();

    if (load_job_table() != 0) {
        fprintf(stderr, "server: cannot open jobs.log\n");
        return 1;
    }
    listen_fd = server_listen((int)port);   /* exits on error */
    log_event("listening on port %ld", port);

    if (start_detached_thread(dispatcher_thread, NULL) != 0) {
        perror("pthread_create");
        return 1;
    }
    accept_forever(listen_fd);
}
