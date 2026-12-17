# Makefile — Team 12 job runner. Owner: Jamoliddin (Operations and report).
# `make` builds ./server ./worker ./client in the repository root.
# Do NOT add -std=c99: journal.h needs the default GNU mode (Details 2 §3).

CC     = gcc
CFLAGS = -Wall -Wextra -g -pthread

# Scheduling policy: priority with aging by default.
# For pure FIFO (live demo, comparison):  make clean && make POLICY=fifo
ifeq ($(POLICY),fifo)
CFLAGS += -DSCHED_POLICY_FIFO
endif

S    = src
HDRS = $(wildcard $(S)/*.h)

SERVER_SRC = $(S)/server.c $(S)/scheduler.c $(S)/jobs.c $(S)/protocol.c
WORKER_SRC = $(S)/worker.c $(S)/protocol.c
CLIENT_SRC = $(S)/client.c $(S)/protocol.c

all: server worker client

server: $(SERVER_SRC) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(SERVER_SRC)

worker: $(WORKER_SRC) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(WORKER_SRC)

client: $(CLIENT_SRC) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(CLIENT_SRC)

clean:
	rm -f server worker client

.PHONY: all clean
