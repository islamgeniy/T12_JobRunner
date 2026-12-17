/*
 * server.h — server types and limits. Owner: Islam.
 * Design and contract with jobs.h / scheduler.h: docs/server.md.
 */
#ifndef SERVER_H
#define SERVER_H

/* Server limits (not protocol). */
#define MAX_WORKERS        16   /* workers connected at once                */
#define MAX_K              64   /* largest K in HELLO                       */
#define CLIENT_IDLE_SEC    30   /* a silent connection is closed            */
#define CANCEL_WAIT_SEC     5   /* wait for REPORT after CANCEL             */
#define DISPATCH_TICK_SEC   1   /* dispatcher wakes at least this often,
                                   so aging sees time pass                  */

/* One connected worker; the array is in server.c under table_lock.
 * RUN / CANCEL are written with table_lock held, so two threads never mix
 * messages on one socket. */
typedef struct {
    int in_use;     /* slot belongs to a connected worker     */
    int fd;         /* worker socket                          */
    int id;         /* 1, 2, 3 ... in connect order (for logs) */
    int k;          /* jobs it may run at once (HELLO)        */
    int busy;       /* slots taken now                        */
} worker_t;

/* Prints "server: ..." to stdout and flushes. Thread-safe; scheduler.c
 * uses it for trace lines. */
void log_event(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif /* SERVER_H */
