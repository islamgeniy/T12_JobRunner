/*
 * client.c — one request, one answer, exit.
 * Owner: Islam (Protocol and client). Wire format: docs/protocol.md.
 *
 *   ./client <host> <port> submit "<command>" <timeout> [priority]
 *   ./client <host> <port> status <id>
 *   ./client <host> <port> cancel <id>
 *   ./client <host> <port> fetch  <id>
 *
 * The server's reply is one line: the first word is the result
 * (OK / NO / UNKNOWN / ERR), the rest is the exact text to print.
 */
#include "protocol.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Exit codes: tell a script what the answer was without parsing the text. */
enum {
    EXIT_OK        = 0,   /* OK */
    EXIT_NO        = 1,   /* NO: already finished / not finished */
    EXIT_UNKNOWN   = 2,   /* UNKNOWN id */
    EXIT_NOCONNECT = 3,   /* cannot connect / server broke the connection */
    EXIT_USAGE     = 4    /* bad arguments, or ERR from the server */
};

#define MAX_ID_LEN 64     /* longer text cannot be one of our ids */

static void usage(void)
{
    fprintf(stderr,
            "usage: client <host> <port> submit \"<command>\" <timeout> [priority]\n"
            "       client <host> <port> status|cancel|fetch <id>\n");
}

/* Prints a connection problem to stderr and returns exit code 3,
 * so callers can write: return fail_connection("..."); */
static int fail_connection(const char *what)
{
    fprintf(stderr, "client: %s\n", what);
    return EXIT_NOCONNECT;
}

/* An id is one word: 1..MAX_ID_LEN bytes, no spaces, no control characters. */
static int is_valid_id(const char *id)
{
    size_t n = strlen(id);

    if (n == 0 || n > MAX_ID_LEN)
        return 0;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)id[i] <= ' ')
            return 0;
    return 1;
}

/* "status" -> "STATUS", "cancel" -> "CANCEL", "fetch" -> "FETCH";
 * NULL for any other verb. */
static const char *wire_verb_for_id_request(const char *verb)
{
    static const char *const verbs[][2] = {
        { "status", "STATUS" }, { "cancel", "CANCEL" }, { "fetch", "FETCH" },
    };

    for (size_t i = 0; i < sizeof verbs / sizeof verbs[0]; i++)
        if (strcmp(verb, verbs[i][0]) == 0)
            return verbs[i][1];
    return NULL;
}

/* submit "<command>" <timeout> [priority]  ->  "SUBMIT <timeout> <priority> <command>"
 * argv points at the command. Returns 0, or -1 (and says why) on bad arguments. */
static int build_submit(int argc, char **argv, char *req, size_t size)
{
    const char *cmd;
    long timeout, priority = 0;

    if (argc != 2 && argc != 3)
        return -1;
    cmd = argv[0];
    if (cmd[0] == '\0' || strlen(cmd) > MAX_CMD || strchr(cmd, '\n') != NULL) {
        fprintf(stderr, "client: command must be 1..%d bytes, without newlines\n", MAX_CMD);
        return -1;
    }
    if (parse_long(argv[1], 1, MAX_TIMEOUT, &timeout) != 0) {
        fprintf(stderr, "client: timeout must be a whole number of seconds >= 1\n");
        return -1;
    }
    if (argc == 3 && parse_long(argv[2], 0, MAX_PRIORITY, &priority) != 0) {
        fprintf(stderr, "client: priority must be 0..%d\n", MAX_PRIORITY);
        return -1;
    }
    /* the command is the LAST field: the rest of the line */
    snprintf(req, size, "SUBMIT %ld %ld %s", timeout, priority, cmd);
    return 0;
}

/* Turns the verb and its arguments into one request line in req.
 * Returns 0, or -1 on bad arguments. */
static int build_request(const char *verb, int argc, char **argv, char *req, size_t size)
{
    const char *wire_verb;

    if (strcmp(verb, "submit") == 0)
        return build_submit(argc, argv, req, size);

    wire_verb = wire_verb_for_id_request(verb);
    if (wire_verb == NULL || argc != 1 || !is_valid_id(argv[0]))
        return -1;
    snprintf(req, size, "%s %s", wire_verb, argv[0]);
    return 0;
}

/* After "OK <nbytes>" to FETCH: copies exactly nbytes of job output from
 * the socket to stdout. Returns 0, or 3 on any problem. */
static int copy_output(int fd, const char *nbytes_text)
{
    char chunk[65536];
    long left;

    if (parse_long(nbytes_text, 0, MAX_OUTPUT, &left) != 0)
        return fail_connection("bad reply from server");

    while (left > 0) {
        size_t n = left < (long)sizeof chunk ? (size_t)left : sizeof chunk;
        if (recv_bytes(fd, chunk, n) != 0)
            return fail_connection("output cut short by server");
        if (send_all(STDOUT_FILENO, chunk, n) != 0)
            return EXIT_NOCONNECT;      /* stdout closed, nothing more to do */
        left -= (long)n;
    }
    return EXIT_OK;
}

/* Prints the reply "WORD rest" where the contract wants it and returns
 * the exit code that matches WORD. For FETCH the output follows on fd. */
static int show_reply(int fd, char *reply, int is_fetch)
{
    char *text = cut_word(reply);

    if (text == NULL)
        text = "";

    if (strcmp(reply, "OK") == 0) {
        if (is_fetch)
            return copy_output(fd, text);       /* text is <nbytes> */
        printf("%s\n", text);
        return EXIT_OK;
    }
    if (strcmp(reply, "NO") == 0) {
        fprintf(is_fetch ? stderr : stdout, "%s\n", text);
        return EXIT_NO;
    }
    if (strcmp(reply, "UNKNOWN") == 0) {
        printf("%s\n", text);
        return EXIT_UNKNOWN;
    }
    if (strcmp(reply, "ERR") == 0) {
        fprintf(stderr, "client: server error: %s\n", text);
        return EXIT_USAGE;
    }
    return fail_connection("bad reply from server");
}

/* Whole client: check args -> connect -> send one request -> read one
 * reply -> print it -> exit with the code that matches the first word. */
int main(int argc, char **argv)
{
    char req[MAX_LINE], reply[MAX_LINE];
    const char *host, *port, *verb;
    int fd, code;

    /* Writing to a socket the server closed must return -1, not kill us. */
    if (ignore_sigpipe() == -1) {
        perror("sigaction");
        return EXIT_USAGE;
    }
    if (argc < 4) {
        usage();
        return EXIT_USAGE;
    }
    host = argv[1];
    port = argv[2];
    verb = argv[3];
    if (build_request(verb, argc - 4, argv + 4, req, sizeof req) != 0) {
        usage();
        return EXIT_USAGE;
    }

    fd = tcp_connect(host, port);
    if (fd < 0) {
        fprintf(stderr, "client: cannot connect to %s:%s\n", host, port);
        return EXIT_NOCONNECT;
    }

    if (send_line(fd, "%s", req) != 0)
        code = fail_connection("cannot send request");
    else if (recv_line(fd, reply, sizeof reply) != 1)
        code = fail_connection("no reply from server");
    else
        code = show_reply(fd, reply, strcmp(verb, "fetch") == 0);

    close(fd);
    return code;
}
