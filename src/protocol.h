/*
 * protocol.h — wire helpers shared by server, worker and client.
 * Owner: Islam. Format: docs/protocol.md.
 *
 * Nobody calls read()/write() on a socket directly: use these.
 * Framing (Slide 10): every message is one '\n'-terminated line; job output
 * in a FETCH / REPORT answer is preceded by its length (like HTTP).
 */
#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <stddef.h>

#define MAX_LINE   4096                 /* one message line, including '\n' */
#define MAX_CMD    3800                 /* job command; fits into a journal line */
#define MAX_OUTPUT (16 * 1024 * 1024)   /* captured job output, bytes */

/* SUBMIT field limits (docs/protocol.md §2.1). */
#define MAX_TIMEOUT  1000000            /* seconds; minimum 1 */
#define MAX_PRIORITY 9                  /* 0 (default, lowest) .. 9 (highest) */

/* Job id = prefix + number: T12-1, T12-2, ... (12 = our team number). */
#define JOB_ID_PREFIX "T12-"

/* Ignore SIGPIPE: a write to a closed socket returns -1 (EPIPE) instead of
 * killing the process. Call once in main. 0 / -1. */
int ignore_sigpipe(void);

/* Connect to host:port over TCP (IPv4 or IPv6). Socket fd, or -1.
 * Unlike client_connect() from net.h it does NOT exit: the client must
 * exit with 3, so the caller prints its own message. */
int tcp_connect(const char *host, const char *port);

/* Write all n bytes, even if write() sends them in parts. 0 / -1. */
int send_all(int fd, const void *data, size_t n);

/* printf-style message; '\n' is added. -1 on error, if too long, or if the
 * text contains '\n' (it would split into two messages). The attribute lets
 * the compiler check fmt against the arguments. */
int send_line(int fd, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/* Read one line up to '\n' into out (without '\n', NUL-terminated), one byte
 * at a time like read_line() from net.h, so it never takes bytes of the next
 * message. 1 = line read; 0 = peer closed (a half line is DROPPED);
 * -1 = error, or the line does not fit into size bytes. */
int recv_line(int fd, char *out, size_t size);

/* Read exactly n bytes (length known, e.g. output after "OK <nbytes>").
 * 0, or -1 on error or if the connection closed early. */
int recv_bytes(int fd, void *out, size_t n);

/* Strict text -> whole number in [min, max]; rejects "", "10abc", overflow.
 * 0 and *out set, or -1. */
int parse_long(const char *s, long min, long max, long *out);

/* Split in place at the first space: "STATUS T12-7" -> line "STATUS",
 * returns "T12-7". NULL if there is no space (line unchanged). */
char *cut_word(char *line);

#endif /* PROTOCOL_H */
