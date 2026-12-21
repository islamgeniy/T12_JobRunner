# Glossary

Operating-system ideas used in the code, in plain words, with where they appear.

**Async-signal-safe**
:   A function that may be called inside a signal handler. Very few are: `write`, `_exit`, setting
    a `volatile sig_atomic_t` flag. `printf` and `malloc` are **not**. See
    [[on_termination_signal]], [[on_sigterm]], [[wake_main_loop]].

**Atomic rename**
:   `rename(tmp, name)` replaces a file in one step: readers see the old file or the new one,
    never half. Used to store job output ([[jobs_save_output]]).

**Condition variable**
:   Lets a thread sleep until another thread says "something changed". Always used with a mutex
    and in a loop. See [[table_changed]], [[wait_for_change]].

**Detached thread**
:   A thread that frees its own resources when it ends; nobody calls `pthread_join` on it
    ([[start_detached_thread]]).

**`EINTR`**
:   The error a blocking system call returns when a signal interrupts it. The right reaction is
    usually "try again" ([[send_all]], [[recv_line]]).

**`exec`**
:   Replaces the program running in a process with another program; the process id stays.
    The worker runs `/bin/sh -c <command>` this way ([[child_exec]]).

**File descriptor (fd)**
:   A small number that names an open file, pipe or socket in a process. Forgetting to `close`
    one is a **leak** (test: [[fd_leak.sh:header|fd_leak.sh]]).

**`FD_CLOEXEC`**
:   A flag on a descriptor: close it automatically on `exec`, so child programs do not inherit
    the worker's socket or other jobs' pipes ([[set_flags]], [[start_job]]).

**`fork`**
:   Creates a copy of the current process. The child continues from the same point; `fork`
    returns 0 in the child and the child's pid in the parent ([[start_job]]).

**`fsync`**
:   Forces data from the OS page cache to the disk now. Without it, "written" data can still be
    lost in a power cut ([[journal_append]], [[jobs_save_output]]).

**Journal (write-ahead log)**
:   An append-only file where every change is written **before** it is applied. After a crash,
    replaying the file rebuilds the state ([[jobs_set_state]], [[jobs_init]]).

**Mutex**
:   A lock: only one thread may hold it at a time. The server has one, [[table_lock]].

**Nagle's algorithm / `TCP_NODELAY`**
:   TCP may delay small writes to join them. `TCP_NODELAY` turns that off so each `REPORT` goes
    out at once ([[worker.c:main]]).

**Pipe**
:   A one-way byte channel between processes. The job writes its stdout/stderr into it; the
    worker reads ([[start_job]], [[read_output]]). When every write end is closed, the reader
    gets EOF.

**`poll`**
:   Waits until one of several descriptors is ready, or a timeout passes. The whole worker is one
    `poll()` loop ([[worker.c:main]], [[poll_timeout]]).

**Process group**
:   A set of processes that can be signalled together with `kill(-pgid, sig)`. Each job gets its
    own, so a timeout kills the shell **and** everything it started ([[child_exec]],
    [[kill_job]]).

**Reaping**
:   Calling `wait`/`waitpid` for a finished child so the OS can free it ([[reap_children]]).

**Self-pipe trick**
:   A signal handler writes one byte into a pipe that the main loop `poll`s, turning a signal into
    a normal event ([[self_pipe]]).

**`SIGCHLD`**
:   Sent to a parent when a child exits or stops ([[on_sigchld]]).

**`SIGKILL`**
:   Signal 9: kills a process at once; it cannot be caught or ignored ([[kill_job]]).

**`SIGPIPE`**
:   Sent when writing to a pipe or socket whose reader is gone; by default it kills the process
    ([[ignore_sigpipe]]).

**`SIGTERM`**
:   The polite "please exit" signal; both the server and the worker handle it
    ([[on_termination_signal]], [[shut_down]]).

**`SO_REUSEADDR`**
:   A socket option that lets a new server bind a port right after the old one died
    ([[server_listen]]).

**`SO_RCVTIMEO`**
:   A socket option: a blocking read gives up after this long ([[set_recv_timeout]]).

**Starvation and aging**
:   Starvation: a low-priority job waits forever because higher ones keep coming. Aging: the
    longer a job waits, the higher its effective priority ([[effective_priority]],
    [[SCHED_AGING_STEP_SEC]]).

**TCP byte stream**
:   TCP delivers bytes, not messages: one `write` may arrive in several `read`s or glued to the
    next one. Hence line framing and length prefixes ([[recv_line]], [[recv_bytes]]).

**Zombie**
:   A child that has exited but was not reaped yet; it keeps an entry in the process table
    (test: [[zombies.sh:header|zombies.sh]]).
