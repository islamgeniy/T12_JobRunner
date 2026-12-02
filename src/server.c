/*
 * server.c — the job runner server.
 * Owner: Islam. Design: docs/server.md. Wire format: docs/protocol.md.
 *
 *   ./server <port>
 *
 * Threads (Slides 16-19):
 *   main        replays jobs.log, listens, accept() loop; one detached
 *               thread per new connection
 *   conn        reads the first line: "HELLO K" = a worker session that
 *               lasts until the worker leaves; anything else = one client
 *               request, one reply, close
 *   dispatcher  sleeps until a job is QUEUED and a worker slot is free,
 *               then journals RUNNING and sends RUN
 *
 * One mutex, table_lock, protects the job table (jobs.c), the workers[]
 * array and every write to a worker socket.
 * Rule: never talk to a CLIENT while holding table_lock
 * ("a lock protects data, not time").
 * Job pointers from jobs.c are valid only while table_lock is held:
 * after waiting on the condition variable, look the job up again.
 */
#include "server.h"
#include "protocol.h"
#include "jobs.h"
#include "scheduler.h"
#include "net.h"                /* server_listen(): socket, SO_REUSEADDR, bind, listen */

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

void slog(const char *fmt, ...)
{
    va_list ap;

    flockfile(stdout);                  /* one whole line, even with many threads */
    fputs("server: ", stdout);
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    fputc('\n', stdout);
    fflush(stdout);                     /* visible at once, also when redirected */
    funlockfile(stdout);
}

/* "T12-7" -> 7. Returns -1 for anything that is not one of our ids. */
static int parse_job_id(const char *id)
{
    size_t n = strlen(JOB_ID_PREFIX);
    long num;

    if (strncmp(id, JOB_ID_PREFIX, n) != 0 || !isdigit((unsigned char)id[n]))
        return -1;
    if (parse_long(id + n, 1, INT_MAX, &num) != 0)
        return -1;
    return (int)num;
}

/* Absolute time "now + seconds", as pthread_cond_timedwait() wants it. */
static struct timespec deadline_in(int seconds)
{
    struct timespec ts;

    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += seconds;
    return ts;
}

/* read() on fd gives up after `seconds` (0 = wait forever). */
static void set_recv_timeout(int fd, int seconds)
{
    struct timeval tv = { seconds, 0 };

    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
}

/* Sends one line to a worker. Call with table_lock held: that is what
 * keeps RUN and CANCEL from two threads apart on the same socket. */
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

/* The least busy worker that still has a free slot, or NULL. */
static worker_t *free_worker(void)
{
    worker_t *best = NULL;

    for (int i = 0; i < MAX_WORKERS; i++) {
        worker_t *w = &workers[i];
        if (w->in_use && w->busy < w->k && (best == NULL || w->busy < best->busy))
            best = w;
    }
    return best;
}

/* ------------------------------------------------------------------ */
/* Signals                                                            */
/* ------------------------------------------------------------------ */

/* SIGTERM / SIGINT: only async-signal-safe work here (Slide 3: "write,
 * _exit, or set a flag"). Every journal line is already on disk, and the
 * OS closes the listening socket, so a new server can start at once
 * (SO_REUSEADDR is set by server_listen in net.h). */
static void on_term(int sig)
{
    static const char msg[] = "server: shutting down\n";
    ssize_t ignored;

    (void)sig;
    ignored = write(STDOUT_FILENO, msg, sizeof msg - 1);
    (void)ignored;
    _exit(0);
}

static void install_signals(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_term;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    ignore_sigpipe();                   /* a dead peer gives EPIPE, not death */
}

/* ------------------------------------------------------------------ */
/* Client requests: one line in, one reply out                        */
/* ------------------------------------------------------------------ */

/* SUBMIT <timeout> <priority> <command...> */
static void do_submit(int fd, char *args)
{
    char *prio_text, *cmd;
    long timeout, prio;
    job_t *j;
    int num = 0;

    prio_text = strchr(args, ' ');
    if (prio_text == NULL) { send_line(fd, "ERR bad request"); return; }
    *prio_text++ = '\0';
    cmd = strchr(prio_text, ' ');
    if (cmd == NULL || cmd[1] == '\0') { send_line(fd, "ERR bad request"); return; }
    *cmd++ = '\0';                      /* the command is the rest of the line */

    if (parse_long(args, 1, 1000000, &timeout) != 0) { send_line(fd, "ERR bad timeout"); return; }
    if (parse_long(prio_text, 0, 9, &prio) != 0) { send_line(fd, "ERR bad priority"); return; }
    if (strlen(cmd) > MAX_CMD) { send_line(fd, "ERR command too long"); return; }

    pthread_mutex_lock(&table_lock);
    j = jobs_submit((int)timeout, (int)prio, cmd);  /* journal line FIRST */
    if (j != NULL) {
        num = j->num;
        pthread_cond_broadcast(&table_changed);      /* wake the dispatcher */
    }
    pthread_mutex_unlock(&table_lock);

    if (num == 0) {
        send_line(fd, "ERR journal");
        return;
    }
    slog("job %s%d accepted: %s", JOB_ID_PREFIX, num, cmd);
    send_line(fd, "OK %s%d", JOB_ID_PREFIX, num);  /* answer LAST */
}

/* STATUS <id> */
static void do_status(int fd, const char *id)
{
    int num = parse_job_id(id);
    char state[64];
    int found = 0;

    pthread_mutex_lock(&table_lock);
    job_t *j = num > 0 ? jobs_find(num) : NULL;
    if (j != NULL) {
        jobs_state_text(j, state, sizeof state);
        found = 1;
    }
    pthread_mutex_unlock(&table_lock);

    if (found)
        send_line(fd, "OK %s%d %s", JOB_ID_PREFIX, num, state);
    else
        send_line(fd, "UNKNOWN %.64s UNKNOWN", id);
}

/* CANCEL <id>: docs/protocol.md §4.2 */
static void do_cancel(int fd, const char *id)
{
    int num = parse_job_id(id);
    int reply;                          /* 0 cancelled, 1 already finished,
                                           2 unknown, 3 journal error */

    pthread_mutex_lock(&table_lock);
    job_t *j = num > 0 ? jobs_find(num) : NULL;

    if (j == NULL) {
        reply = 2;
    } else if (jobs_is_final(j)) {
        reply = 1;
    } else if (j->state == JOB_QUEUED) {
        /* not started yet: no worker involved */
        reply = jobs_set_state(j, JOB_CANCELLED, 0) == 0 ? 0 : 3;
    } else {
        /* RUNNING: its worker kills the process group and sends REPORT */
        struct timespec until = deadline_in(CANCEL_WAIT_SEC);

        j->cancel_requested = 1;
        if (j->worker >= 0)
            send_to_worker(&workers[j->worker], "CANCEL %s%d", JOB_ID_PREFIX, num);

        /* Wait for the REPORT (or the worker leaving). Re-find the job
         * after every wait: the table may have moved meanwhile. */
        while ((j = jobs_find(num)) != NULL && !jobs_is_final(j))
            if (pthread_cond_timedwait(&table_changed, &table_lock, &until) == ETIMEDOUT)
                break;

        if (j != NULL && !jobs_is_final(j)) {
            slog("job %s%d: no REPORT within %d s, marked CANCELLED",
                 JOB_ID_PREFIX, num, CANCEL_WAIT_SEC);
            reply = jobs_set_state(j, JOB_CANCELLED, 0) == 0 ? 0 : 3;
        } else {
            /* the job may have finished on its own just before the kill */
            reply = (j != NULL && j->state == JOB_CANCELLED) ? 0 : 1;
        }
    }
    pthread_mutex_unlock(&table_lock);

    switch (reply) {
    case 0:  slog("job %s%d cancelled", JOB_ID_PREFIX, num);
             send_line(fd, "OK %s%d CANCELLED", JOB_ID_PREFIX, num);          break;
    case 1:  send_line(fd, "NO %s%d ALREADY FINISHED", JOB_ID_PREFIX, num);    break;
    case 2:  send_line(fd, "UNKNOWN %.64s UNKNOWN", id);                       break;
    default: send_line(fd, "ERR journal");                                     break;
    }
}

/* FETCH <id>: "OK <nbytes>" and exactly nbytes of output. */
static void do_fetch(int fd, const char *id)
{
    int num = parse_job_id(id);
    int found, finished = 0;
    size_t n = 0;
    char *data;

    pthread_mutex_lock(&table_lock);
    job_t *j = num > 0 ? jobs_find(num) : NULL;
    found = j != NULL;
    if (found)
        finished = jobs_is_final(j);
    pthread_mutex_unlock(&table_lock);

    if (!found) { send_line(fd, "UNKNOWN %.64s UNKNOWN", id); return; }
    if (!finished) { send_line(fd, "NO %s%d NOT FINISHED", JOB_ID_PREFIX, num); return; }

    /* A final job's out/<id> never changes, so it is read without the lock. */
    data = jobs_load_output(num, &n);
    if (data == NULL)
        n = 0;                          /* e.g. cancelled before it ever ran */
    if (send_line(fd, "OK %zu", n) == 0 && n > 0)
        send_all(fd, data, n);
    free(data);
}

static void handle_client(int fd, char *line)
{
    char *arg = strchr(line, ' ');

    if (arg != NULL)
        *arg++ = '\0';                  /* line = verb, arg = the rest */
    else
        arg = "";

    if (strcmp(line, "SUBMIT") == 0)       do_submit(fd, arg);
    else if (strcmp(line, "STATUS") == 0)  do_status(fd, arg);
    else if (strcmp(line, "CANCEL") == 0)  do_cancel(fd, arg);
    else if (strcmp(line, "FETCH") == 0)   do_fetch(fd, arg);
    else                                   send_line(fd, "ERR bad request");
}

/* ------------------------------------------------------------------ */
/* Workers                                                            */
/* ------------------------------------------------------------------ */

/* REPORT <id> <nbytes> <state...>, then nbytes of output.
 * Returns 0, or -1 if the worker broke the protocol (drop it). */
static int do_report(worker_t *w, char *args)
{
    int slot = (int)(w - workers);
    char *nbytes_text, *state_text, *out;
    long nbytes;
    job_state_t st;
    int code, num, known;
    job_t *j;

    nbytes_text = strchr(args, ' ');
    if (nbytes_text == NULL) return -1;
    *nbytes_text++ = '\0';
    state_text = strchr(nbytes_text, ' ');
    if (state_text == NULL) return -1;
    *state_text++ = '\0';

    if (parse_long(nbytes_text, 0, MAX_OUTPUT, &nbytes) != 0) return -1;
    if (jobs_parse_state(state_text, &st, &code) != 0) return -1;

    out = malloc(nbytes > 0 ? (size_t)nbytes : 1);
    if (out == NULL) return -1;
    if (recv_bytes(w->fd, out, (size_t)nbytes) != 0) { free(out); return -1; }

    num = parse_job_id(args);
    pthread_mutex_lock(&table_lock);
    j = num > 0 ? jobs_find(num) : NULL;
    known = j != NULL && j->worker == slot;
    pthread_mutex_unlock(&table_lock);

    /* Output goes to out/<id> BEFORE the final STATE line (Details 2 §2).
     * Disk work happens without the lock. */
    if (known && jobs_save_output(num, out, (size_t)nbytes) != 0)
        slog("job %s: cannot save output", args);
    free(out);
    if (!known) {
        slog("worker %d: REPORT for %s ignored (not its job)", w->id, args);
        return 0;
    }

    pthread_mutex_lock(&table_lock);
    j = jobs_find(num);
    if (j != NULL && j->worker == slot) {
        j->worker = -1;
        w->busy--;                      /* the slot is free again */
        if (j->state == JOB_RUNNING) {
            if (jobs_set_state(j, st, code) == 0)
                slog("job %s finished: %s", args, state_text);
            else
                slog("job %s: journal write failed", args);
        }
        /* else: already final (cancel timed out): keep it, §4.2 */
        pthread_cond_broadcast(&table_changed);
    }
    pthread_mutex_unlock(&table_lock);
    return 0;
}

/* The worker's connection ended (BYE, EOF, error or protocol error). */
static void worker_gone(worker_t *w)
{
    int slot = (int)(w - workers), id = w->id;

    pthread_mutex_lock(&table_lock);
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
            /* it did not report: run it again elsewhere (protocol.md §3) */
            jobs_set_state(j, JOB_QUEUED, 0);
            slog("job %s%d requeued", JOB_ID_PREFIX, j->num);
        }
    }
    close(w->fd);
    w->in_use = 0;
    pthread_cond_broadcast(&table_changed);
    pthread_mutex_unlock(&table_lock);
    slog("worker %d disconnected", id);
}

/* "HELLO <K>" was the first line: serve this worker until it leaves. */
static void worker_session(int fd, const char *k_text)
{
    char line[MAX_LINE];
    worker_t *w = NULL;
    long k;

    if (parse_long(k_text, 1, MAX_K, &k) != 0) {
        close(fd);
        return;
    }

    pthread_mutex_lock(&table_lock);
    for (int i = 0; i < MAX_WORKERS && w == NULL; i++)
        if (!workers[i].in_use)
            w = &workers[i];
    if (w != NULL) {
        w->in_use = 1;
        w->fd = fd;
        w->id = next_worker_id++;
        w->k = (int)k;
        w->busy = 0;
        pthread_cond_broadcast(&table_changed);     /* new free slots */
    }
    pthread_mutex_unlock(&table_lock);

    if (w == NULL) {
        slog("too many workers, connection refused");
        close(fd);
        return;
    }
    slog("worker %d connected, K=%ld", w->id, k);
    set_recv_timeout(fd, 0);            /* a worker may be quiet for hours */

    /* Only this thread reads the worker socket. */
    while (recv_line(fd, line, sizeof line) == 1) {
        if (strncmp(line, "REPORT ", 7) == 0) {
            if (do_report(w, line + 7) != 0) {
                slog("worker %d: bad REPORT, dropping it", w->id);
                break;
            }
        } else if (strcmp(line, "BYE") == 0) {
            break;
        } else {
            slog("worker %d: unknown message ignored", w->id);
        }
    }
    worker_gone(w);
}

/* ------------------------------------------------------------------ */
/* Threads                                                            */
/* ------------------------------------------------------------------ */

static void *conn_thread(void *arg)
{
    int fd = (int)(intptr_t)arg;
    char line[MAX_LINE];

    set_recv_timeout(fd, CLIENT_IDLE_SEC);   /* a silent nc does not live forever */
    if (recv_line(fd, line, sizeof line) != 1) {
        close(fd);                           /* closed, timed out, or too long */
        return NULL;
    }
    if (strncmp(line, "HELLO ", 6) == 0) {
        worker_session(fd, line + 6);        /* closes fd itself */
    } else {
        handle_client(fd, line);
        close(fd);
    }
    return NULL;
}

/* Waits until some job is QUEUED and some worker has a free slot.
 * The policy (scheduler.c) decides WHICH job; this thread decides WHEN. */
static void *dispatcher(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&table_lock);
    for (;;) {
        worker_t *w = free_worker();
        job_t *j = w != NULL ? sched_next(time(NULL)) : NULL;

        if (j == NULL) {
            /* timed, so a policy with aging is asked again as time passes */
            struct timespec until = deadline_in(DISPATCH_TICK_SEC);
            pthread_cond_timedwait(&table_changed, &table_lock, &until);
            continue;
        }

        if (jobs_set_state(j, JOB_RUNNING, 0) != 0) {   /* journal FIRST */
            struct timespec until = deadline_in(DISPATCH_TICK_SEC);
            slog("job %s%d: journal write failed, will retry", JOB_ID_PREFIX, j->num);
            pthread_cond_timedwait(&table_changed, &table_lock, &until);
            continue;
        }
        j->worker = (int)(w - workers);
        j->cancel_requested = 0;
        w->busy++;

        /* If this send fails the worker is gone; its own thread notices
         * the EOF and requeues the job in worker_gone(). */
        send_to_worker(w, "RUN %s%d %d %s", JOB_ID_PREFIX, j->num, j->timeout, j->cmd);
        slog("job %s%d sent to worker %d (busy %d/%d)",
             JOB_ID_PREFIX, j->num, w->id, w->busy, w->k);
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* main                                                               */
/* ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
    long port;
    int listen_fd, rc;
    pthread_t tid;

    if (argc != 2 || parse_long(argv[1], 1, 65535, &port) != 0) {
        fprintf(stderr, "usage: server <port>\n");
        return 2;
    }
    install_signals();

    /* Details 2 §2: rebuild the table from jobs.log BEFORE listening. */
    pthread_mutex_lock(&table_lock);
    rc = jobs_init("jobs.log");
    pthread_mutex_unlock(&table_lock);
    if (rc != 0) {
        fprintf(stderr, "server: cannot open jobs.log\n");
        return 1;
    }

    listen_fd = server_listen((int)port);   /* exits with a message on error */
    slog("listening on port %ld", port);

    if (pthread_create(&tid, NULL, dispatcher, NULL) != 0) {
        perror("pthread_create");
        return 1;
    }
    pthread_detach(tid);

    for (;;) {
        int c = accept(listen_fd, NULL, NULL);
        if (c < 0) {
            if (errno != EINTR && errno != ECONNABORTED) {
                perror("accept");       /* e.g. EMFILE: keep serving others */
                usleep(100000);         /* and do not spin at 100% CPU */
            }
            continue;
        }
        if (pthread_create(&tid, NULL, conn_thread, (void *)(intptr_t)c) != 0) {
            perror("pthread_create");
            close(c);
            continue;
        }
        pthread_detach(tid);
    }
}
