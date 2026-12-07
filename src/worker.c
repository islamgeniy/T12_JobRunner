/*
 * worker.c — runs jobs for the server.
 * Owner: Mirakbar (Worker and limits).
 *
 *   ./worker <server-host> <server-port> [K]
 *
 * Wire protocol: docs/protocol.md §3.
 *   W -> S  HELLO <K>
 *   S -> W  RUN <id> <timeout> <command>     |  CANCEL <id>
 *   W -> S  REPORT <id> <nbytes> <state>  + nbytes of output
 *   W -> S  BYE                              (on SIGTERM, after the REPORTs)
 *
 * Design: ONE thread and one poll() loop. poll() waits on
 *   - the server socket   (RUN / CANCEL arrive at any moment),
 *   - one pipe per job    (the job's stdout + stderr),
 *   - a "self-pipe"       (the SIGCHLD / SIGTERM handlers write one byte
 *                          into it, so poll() wakes up at once),
 * and its timeout is the nearest job deadline. Because only this thread
 * ever writes to the socket, a REPORT can never be mixed with another
 * message, and no mutex is needed (docs/protocol.md §3.1).
 *
 * Every job:
 *   fork -> child: own process group, stdout+stderr -> pipe, stdin from
 *           /dev/null, exec /bin/sh -c "<command>";
 *   parent: reads the pipe, kills the whole GROUP on timeout / cancel /
 *           SIGTERM, remembers WHY it killed it, reaps it with waitpid,
 *           and sends REPORT when the child is reaped AND the pipe is at EOF.
 */
#include "protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_K           64      /* the server accepts K in 1..64 (server.h)    */
#define READ_CHUNK      65536   /* bytes read from a job pipe at once           */
#define LEFTOVER_MS     1000    /* after the shell is reaped, wait this long at
                                   most for the pipe to close (see on_reaped)   */
#define SHUTDOWN_SEND_S 1       /* send timeout while shutting down: the whole
                                   SIGTERM path must finish within 2 s          */

/* Why the WORKER killed a job. waitpid() only says "killed by SIGKILL";
 * it cannot tell a timeout from a cancel from a shutdown, so we remember. */
typedef enum {
    KILL_NONE = 0,              /* we did not kill it                          */
    KILL_TIMEOUT,               /* -> KILLED TIMEOUT                           */
    KILL_CANCEL,                /* -> CANCELLED                                */
    KILL_SHUTDOWN               /* SIGTERM on the worker -> KILLED SIGNAL 9    */
} kill_reason_t;

typedef struct {
    int           in_use;
    char          id[32];       /* "T12-7"                                     */
    pid_t         pid;          /* the child; also its process group id        */
    int           out_fd;       /* read end of the output pipe, -1 at EOF      */
    char         *out;          /* captured output (malloc'd, grows)           */
    size_t        len, cap;
    long long     deadline_ms;  /* monotonic time when the timeout fires       */
    kill_reason_t reason;
    int           reaped;       /* waitpid() returned it                       */
    int           status;       /* ... with this status                        */
    long long     reaped_ms;    /* when it was reaped                          */
} job_t;

static job_t jobs[MAX_K];
static int   k_slots = 1;
static int   server_fd = -1;

/* Self-pipe and flags shared with the signal handlers. The handlers only
 * set a flag and write() one byte: both are async-signal-safe (Slide 3). */
static int self_pipe[2] = { -1, -1 };
static volatile sig_atomic_t got_sigterm = 0;

/* ------------------------------------------------------------------ */
/* Small helpers                                                      */
/* ------------------------------------------------------------------ */

static long long now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);    /* not affected by clock changes */
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void set_flags(int fd, int fd_flags, int fl_flags)
{
    if (fd_flags)
        fcntl(fd, F_SETFD, fcntl(fd, F_GETFD) | fd_flags);
    if (fl_flags)
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | fl_flags);
}

static void wake_main_loop(void)
{
    int saved = errno;                      /* a handler must not change errno */
    char b = 1;

    (void)write(self_pipe[1], &b, 1);       /* full pipe = already awake: fine */
    errno = saved;
}

static void on_sigchld(int sig) { (void)sig; wake_main_loop(); }
static void on_sigterm(int sig) { (void)sig; got_sigterm = 1; wake_main_loop(); }

static int install_handler(int sig, void (*fn)(int))
{
    struct sigaction sa;

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = fn;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;               /* the self-pipe wakes poll() anyway */
    return sigaction(sig, &sa, NULL);
}

static job_t *find_job(const char *id)
{
    for (int i = 0; i < k_slots; i++)
        if (jobs[i].in_use && strcmp(jobs[i].id, id) == 0)
            return &jobs[i];
    return NULL;
}

static job_t *free_slot(void)
{
    for (int i = 0; i < k_slots; i++)
        if (!jobs[i].in_use)
            return &jobs[i];
    return NULL;
}

static int running_jobs(void)
{
    int n = 0;

    for (int i = 0; i < k_slots; i++)
        n += jobs[i].in_use;
    return n;
}

/* Kills the job's whole process group: `sh -c "sleep 100"` is two
 * processes, and killing only the shell would leave sleep running.
 * The FIRST reason sticks: a timeout that is followed by SIGTERM is
 * still a timeout. */
static void kill_job(job_t *j, kill_reason_t why)
{
    if (j->reaped)
        return;                             /* already finished by itself */
    if (j->reason == KILL_NONE)
        j->reason = why;
    kill(-j->pid, SIGKILL);                 /* minus = the process group */
}

/* ------------------------------------------------------------------ */
/* Starting a job                                                     */
/* ------------------------------------------------------------------ */

/* Runs in the child, between fork and exec. Never returns. */
static void child_exec(int out_w, const char *cmd)
{
    int devnull;

    setpgid(0, 0);                          /* own group, so kill(-pid) gets all */

    /* Undo what the worker changed and exec would keep: an IGNORED signal
     * stays ignored after exec, so `yes | head -1` would misbehave. */
    signal(SIGPIPE, SIG_DFL);
    signal(SIGCHLD, SIG_DFL);
    signal(SIGTERM, SIG_DFL);

    dup2(out_w, STDOUT_FILENO);             /* stdout -> pipe */
    dup2(out_w, STDERR_FILENO);             /* stderr -> same pipe ("No such file") */
    close(out_w);

    devnull = open("/dev/null", O_RDONLY);  /* a job never reads the worker's tty */
    if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        close(devnull);
    }
    /* Every other descriptor (socket, self-pipe, other jobs' pipes) has
     * FD_CLOEXEC and closes by itself in exec. */

    execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
    _exit(127);                             /* exec failed, like "command not found" */
}

/* Sends REPORT for a job that could not even be started. */
static void report_failed_start(const char *id, const char *why)
{
    char msg[128];
    int n = snprintf(msg, sizeof msg, "worker: cannot start job: %s\n", why);

    if (send_line(server_fd, "REPORT %s %d DONE 127", id, n) == 0)
        send_all(server_fd, msg, (size_t)n);
    printf("worker: job %s not started: %s\n", id, why);
}

/* RUN <id> <timeout> <command> */
static void start_job(char *args)
{
    char *timeout_text = cut_word(args);
    char *cmd = timeout_text != NULL ? cut_word(timeout_text) : NULL;
    long timeout;
    int fds[2];
    job_t *j;
    pid_t pid;

    if (cmd == NULL || strlen(args) >= sizeof jobs[0].id
        || parse_long(timeout_text, 1, MAX_TIMEOUT, &timeout) != 0) {
        printf("worker: bad RUN message ignored\n");
        return;
    }
    if ((j = free_slot()) == NULL) {        /* the server counts slots; just in case */
        report_failed_start(args, "no free slot");
        return;
    }
    if (pipe(fds) != 0) {
        report_failed_start(args, "pipe failed");
        return;
    }
    set_flags(fds[0], FD_CLOEXEC, O_NONBLOCK);  /* read end: ours, never blocks */
    set_flags(fds[1], FD_CLOEXEC, 0);           /* write end: dup2 clears it in child */

    fflush(stdout);                         /* do not copy unprinted text into the child */
    pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        report_failed_start(args, "fork failed");
        return;
    }
    if (pid == 0) {
        close(fds[0]);
        child_exec(fds[1], cmd);
    }

    /* Parent. setpgid here too: whichever of parent/child runs first,
     * the group exists before we might kill it. */
    setpgid(pid, pid);
    close(fds[1]);                          /* else the pipe never reaches EOF */

    memset(j, 0, sizeof *j);
    j->in_use = 1;
    snprintf(j->id, sizeof j->id, "%s", args);
    j->pid = pid;
    j->out_fd = fds[0];
    j->deadline_ms = now_ms() + timeout * 1000LL;
    printf("worker: job %s started (pid %d, timeout %ld s): %s\n",
           j->id, (int)pid, timeout, cmd);
}

/* CANCEL <id> */
static void cancel_job(const char *id)
{
    job_t *j = find_job(id);

    if (j == NULL) {                        /* already reported: the server knows */
        printf("worker: CANCEL %s: not running here\n", id);
        return;
    }
    kill_job(j, KILL_CANCEL);
    printf("worker: job %s cancelled\n", j->id);
}

/* ------------------------------------------------------------------ */
/* Output, reaping and REPORT                                         */
/* ------------------------------------------------------------------ */

/* Reads everything the pipe has now. Keeps at most MAX_OUTPUT bytes but
 * goes on reading (and dropping) the rest, or the job would block forever
 * on a full pipe (docs/protocol.md §3). */
static void read_output(job_t *j)
{
    char buf[READ_CHUNK];

    while (j->out_fd >= 0) {
        ssize_t got = read(j->out_fd, buf, sizeof buf);

        if (got > 0) {
            size_t keep = (size_t)got;

            if (j->len + keep > MAX_OUTPUT)
                keep = MAX_OUTPUT - j->len;
            if (keep > 0 && j->len + keep > j->cap) {
                size_t cap = j->cap ? j->cap : 4096;
                char *p;

                while (cap < j->len + keep)
                    cap *= 2;
                if (cap > MAX_OUTPUT)
                    cap = MAX_OUTPUT;
                if ((p = realloc(j->out, cap)) == NULL)
                    keep = 0;               /* out of memory: drop, keep draining */
                else {
                    j->out = p;
                    j->cap = cap;
                }
            }
            memcpy(j->out + j->len, buf, keep);
            j->len += keep;
        } else if (got == 0) {              /* EOF: every writer has closed it */
            close(j->out_fd);
            j->out_fd = -1;
        } else if (errno == EINTR) {
            continue;
        } else {
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                close(j->out_fd);           /* real error: treat as EOF */
                j->out_fd = -1;
            }
            return;                         /* nothing more for now */
        }
    }
}

/* The job's final state, as text for REPORT.
 * THIS is the line that turns our timeout kill into KILLED TIMEOUT and
 * not DONE 0 or KILLED SIGNAL 9: the kill reason we remembered wins,
 * but only if the child really died from our SIGKILL. If it had already
 * exited by itself (a race with the timer or with CANCEL), the honest
 * answer is its real status. */
static void state_text(const job_t *j, char *buf, size_t size)
{
    int st = j->status;

    if (WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL && j->reason != KILL_NONE) {
        switch (j->reason) {
        case KILL_TIMEOUT:  snprintf(buf, size, "KILLED TIMEOUT");  return;
        case KILL_CANCEL:   snprintf(buf, size, "CANCELLED");       return;
        case KILL_SHUTDOWN: snprintf(buf, size, "KILLED SIGNAL 9"); return;
        default:            break;
        }
    }
    if (WIFEXITED(st))
        snprintf(buf, size, "DONE %d", WEXITSTATUS(st));
    else if (WIFSIGNALED(st))
        snprintf(buf, size, "KILLED SIGNAL %d", WTERMSIG(st));  /* e.g. kill -9 by someone else */
    else
        snprintf(buf, size, "KILLED SIGNAL 9");
}

/* Sends REPORT and frees the slot. Called only when the child is reaped
 * and its pipe is closed, so the output is complete. */
static void finish_job(job_t *j)
{
    char state[64];

    state_text(j, state, sizeof state);
    if (send_line(server_fd, "REPORT %s %zu %s", j->id, j->len, state) != 0
        || send_all(server_fd, j->out, j->len) != 0)
        printf("worker: REPORT %s not delivered (server gone?)\n", j->id);
    printf("worker: job %s finished: %s (%zu bytes of output)\n", j->id, state, j->len);

    if (j->out_fd >= 0)
        close(j->out_fd);
    free(j->out);
    memset(j, 0, sizeof *j);
    j->out_fd = -1;
}

static void on_reaped(job_t *j, int status)
{
    j->reaped = 1;
    j->status = status;
    j->reaped_ms = now_ms();

    /* The shell is gone, but something it started in the background
     * (`sleep 100 &`) may still be alive and hold the pipe open.
     * The job is over: clean up its whole group. Harmless if the group
     * is already empty (kill returns ESRCH). */
    kill(-j->pid, SIGKILL);
    read_output(j);                         /* whatever is still in the pipe */
}

/* Homework 1 reaper: waitpid(-1, ..., WNOHANG) in a loop. Collects every
 * finished child, so there are never zombies. */
static void reap_children(void)
{
    int status;
    pid_t pid;

    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        for (int i = 0; i < k_slots; i++)
            if (jobs[i].in_use && !jobs[i].reaped && jobs[i].pid == pid) {
                on_reaped(&jobs[i], status);
                break;
            }
    }
}

/* Reports every job that is completely finished. */
static void report_finished(void)
{
    long long now = now_ms();

    for (int i = 0; i < k_slots; i++) {
        job_t *j = &jobs[i];

        if (!j->in_use || !j->reaped)
            continue;
        /* A process that left the group (setsid) can keep the pipe open
         * forever; do not wait for it longer than LEFTOVER_MS. */
        if (j->out_fd < 0 || now - j->reaped_ms >= LEFTOVER_MS)
            finish_job(j);
    }
}

/* Kills jobs whose time is up. */
static void check_timeouts(void)
{
    long long now = now_ms();

    for (int i = 0; i < k_slots; i++)
        if (jobs[i].in_use && !jobs[i].reaped && jobs[i].reason == KILL_NONE
            && now >= jobs[i].deadline_ms) {
            printf("worker: job %s timed out\n", jobs[i].id);
            kill_job(&jobs[i], KILL_TIMEOUT);
        }
}

/* How long poll() may sleep: until the nearest deadline, -1 = no limit. */
static int poll_timeout(void)
{
    long long now = now_ms(), best = -1;

    for (int i = 0; i < k_slots; i++) {
        long long t;

        if (!jobs[i].in_use)
            continue;
        if (jobs[i].reaped)
            t = jobs[i].reaped_ms + LEFTOVER_MS;
        else if (jobs[i].reason == KILL_NONE)
            t = jobs[i].deadline_ms;
        else
            continue;                       /* killed: SIGCHLD will wake us */
        if (best < 0 || t < best)
            best = t;
    }
    if (best < 0)
        return -1;
    return best <= now ? 0 : (int)(best - now);
}

/* ------------------------------------------------------------------ */
/* Messages from the server                                           */
/* ------------------------------------------------------------------ */

/* Reads one message. Returns 0, or -1 when the server is gone. */
static int handle_server_message(void)
{
    char line[MAX_LINE];
    char *args;

    if (recv_line(server_fd, line, sizeof line) != 1)
        return -1;
    args = cut_word(line);

    if (strcmp(line, "RUN") == 0 && args != NULL)
        start_job(args);
    else if (strcmp(line, "CANCEL") == 0 && args != NULL)
        cancel_job(args);
    else
        printf("worker: unknown message ignored: %s\n", line);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Shutdown                                                           */
/* ------------------------------------------------------------------ */

/* SIGTERM, or the server closed the connection: kill every job, reap it,
 * report it (best effort), say BYE, exit. Never hangs: a SIGKILLed child
 * dies at once, and socket writes give up after SHUTDOWN_SEND_S. */
static void shut_down(int server_alive)
{
    struct timeval tv = { SHUTDOWN_SEND_S, 0 };

    setsockopt(server_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    for (int i = 0; i < k_slots; i++)
        if (jobs[i].in_use)
            kill_job(&jobs[i], KILL_SHUTDOWN);

    for (int i = 0; i < k_slots; i++) {
        job_t *j = &jobs[i];
        int status;

        if (!j->in_use)
            continue;
        if (!j->reaped) {
            while (waitpid(j->pid, &status, 0) < 0 && errno == EINTR)
                ;                           /* blocking wait: it was SIGKILLed */
            on_reaped(j, status);
        }
        if (server_alive)
            finish_job(j);                  /* REPORT ... KILLED SIGNAL 9 */
        else {
            printf("worker: job %s killed\n", j->id);
            if (j->out_fd >= 0)
                close(j->out_fd);
            free(j->out);
            memset(j, 0, sizeof *j);
        }
    }
    reap_children();                        /* anything left: no zombies */

    if (server_alive)
        send_line(server_fd, "BYE");
    close(server_fd);
    printf("worker: exiting\n");
    fflush(stdout);
}

/* ------------------------------------------------------------------ */
/* main                                                               */
/* ------------------------------------------------------------------ */

int main(int argc, char *argv[])
{
    long k = 1;

    if (argc < 3 || argc > 4
        || (argc == 4 && parse_long(argv[3], 1, MAX_K, &k) != 0)) {
        fprintf(stderr, "usage: %s <server-host> <server-port> [K]   (K = 1..%d)\n",
                argv[0], MAX_K);
        return 4;
    }
    k_slots = (int)k;
    setvbuf(stdout, NULL, _IOLBF, 0);       /* one event per line, even into a file */
    for (int i = 0; i < MAX_K; i++)
        jobs[i].out_fd = -1;

    ignore_sigpipe();                       /* a dead server = write() returns -1 */
    if (pipe(self_pipe) != 0) {
        perror("worker: pipe");
        return 1;
    }
    set_flags(self_pipe[0], FD_CLOEXEC, O_NONBLOCK);
    set_flags(self_pipe[1], FD_CLOEXEC, O_NONBLOCK);
    install_handler(SIGCHLD, on_sigchld);
    install_handler(SIGTERM, on_sigterm);

    server_fd = tcp_connect(argv[1], argv[2]);
    if (server_fd < 0) {
        fprintf(stderr, "worker: cannot connect to %s:%s\n", argv[1], argv[2]);
        return 3;
    }
    set_flags(server_fd, FD_CLOEXEC, 0);    /* jobs must not inherit the socket */
    {
        /* REPORT is two writes (line, then output). With Nagle's algorithm
         * the second small write waits for the server's delayed ACK, about
         * 40 ms per job. TCP_NODELAY sends each write at once. */
        int one = 1;
        setsockopt(server_fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    }
    if (send_line(server_fd, "HELLO %d", k_slots) != 0) {
        fprintf(stderr, "worker: cannot talk to %s:%s\n", argv[1], argv[2]);
        return 3;
    }
    printf("worker: connected to %s:%s, K=%d\n", argv[1], argv[2], k_slots);

    for (;;) {
        struct pollfd pfd[2 + MAX_K];
        job_t *owner[2 + MAX_K];
        int n = 0;

        if (got_sigterm) {
            shut_down(1);
            return 0;
        }

        pfd[n].fd = self_pipe[0];   pfd[n].events = POLLIN; owner[n++] = NULL;
        pfd[n].fd = server_fd;      pfd[n].events = POLLIN; owner[n++] = NULL;
        for (int i = 0; i < k_slots; i++)
            if (jobs[i].in_use && jobs[i].out_fd >= 0) {
                pfd[n].fd = jobs[i].out_fd;
                pfd[n].events = POLLIN;
                owner[n++] = &jobs[i];
            }

        if (poll(pfd, (nfds_t)n, poll_timeout()) < 0 && errno != EINTR) {
            perror("worker: poll");
            shut_down(0);
            return 1;
        }

        if (pfd[0].revents & POLLIN) {      /* a signal arrived: empty the self-pipe */
            char drain[64];
            while (read(self_pipe[0], drain, sizeof drain) > 0)
                ;
        }
        for (int i = 2; i < n; i++)         /* job output (POLLHUP = writer closed) */
            if (pfd[i].revents & (POLLIN | POLLHUP | POLLERR))
                read_output(owner[i]);

        reap_children();
        check_timeouts();
        report_finished();

        if (pfd[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            if (handle_server_message() != 0) {
                printf("worker: server closed the connection (%d job(s) running)\n",
                       running_jobs());
                shut_down(0);
                return 1;
            }
        }
    }
}
