/*
 * server.h — types and limits of the job runner server.
 * Owner: Islam (server). Design and the contract with jobs.h / scheduler.h:
 * docs/server.md. Wire format: docs/protocol.md.
 */
#ifndef SERVER_H
#define SERVER_H

/* Limits of the server (not of the protocol). */
#define MAX_WORKERS        16   /* workers connected at the same time        */
#define MAX_K              64   /* largest K a worker may announce in HELLO  */
#define CLIENT_IDLE_SEC    30   /* a connection that says nothing is closed  */
#define CANCEL_WAIT_SEC     5   /* wait this long for REPORT after CANCEL    */
#define DISPATCH_TICK_SEC   1   /* dispatcher wakes at least this often, so
                                   a policy with aging sees time pass        */

/* One connected worker. The array of these lives in server.c and is
 * protected by table_lock, like the job table.
 * All writes to a worker socket (RUN, CANCEL) happen with table_lock held,
 * so two threads never mix their messages on one socket. */
typedef struct {
    int in_use;     /* this slot belongs to a connected worker            */
    int fd;         /* the worker's socket                                */
    int id;         /* 1, 2, 3 ... in the order workers connected (logs)  */
    int k;          /* how many jobs it may run at once (from HELLO)      */
    int busy;       /* how many of its slots are taken right now          */
} worker_t;

/* Prints one event line "server: ..." to stdout and flushes it.
 * Safe to call from any thread. scheduler.c may use it for trace lines. */
void log_event(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif /* SERVER_H */
