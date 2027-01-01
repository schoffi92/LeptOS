# Signals

A signal is a small number sent to a process, or to one thread of a
process. It says that something happened: Ctrl+C was pressed, a child
ended, a timer ran out, the terminal window closed, or someone asked the
program to end. Each process decides what each signal does to it: the
default, nothing at all (ignore it), or a function of its own (a
handler).

LeptOS has POSIX signals between processes since the signals phase:
`kill`, `sigaction`, blocking, process groups and sessions, job control
on terminals, and signals for single threads. This page explains how they
work, from the shell down to the kernel.

## What a user sees

In a Terminal:

| Keys | Signal | What it does by default |
|---|---|---|
| Ctrl+C | SIGINT | ends the program in front |
| Ctrl+\ | SIGQUIT | ends it too |
| Ctrl+Z | SIGTSTP | stops it; `fg` goes on with it, `bg` lets it run behind |
| (resizing the window) | SIGWINCH | nothing, unless the program asks |
| (closing the window) | SIGHUP | ends what runs in it |

The shell does job control (see `docs/shell.md`):

```
$ sleep 100
^Z
[1]+  Stopped               sleep 100
$ bg
[1]+ sleep 100 &
$ jobs
[1]+  Running               sleep 100
$ kill %1
[1]+  Killed (SIGTERM)      sleep 100
```

`kill PID` sends SIGTERM to a process, `kill -9 PID` (or `kill -s KILL`)
sends SIGKILL, which no program can catch, and `kill -- -PGID` signals a
whole process group. `kill -l` lists the signals. You may signal your own
processes; root may signal any. `ps` shows a stopped process with the
state `T`, with its process group (`PGID`) and session (`SID`).

A program that a signal ended has `$?` = 128 + the signal: 130 after
Ctrl+C, 143 after `kill`, 137 after `kill -9`.

## The signals

The numbers are newlib's, so the kernel and `<signal.h>` agree without a
table between them.

| Signal | Number | Default | When it comes |
|---|---|---|---|
| SIGHUP | 1 | end | the terminal hung up (its window closed) |
| SIGINT | 2 | end | Ctrl+C |
| SIGQUIT | 3 | end* | Ctrl+\ |
| SIGILL | 4 | end* | an instruction the CPU does not know |
| SIGTRAP | 5 | end* | a breakpoint (`int3`) |
| SIGABRT | 6 | end* | `abort()` |
| SIGFPE | 8 | end* | division by zero, an SSE/x87 exception |
| SIGKILL | 9 | end | always ends; cannot be caught, blocked or ignored |
| SIGBUS | 10 | end* | an alignment check |
| SIGSEGV | 11 | end* | memory the program may not touch |
| SIGSYS | 12 | end* | |
| SIGPIPE | 13 | end | a write to a pipe or socket nobody reads |
| SIGALRM | 14 | end | `alarm`, `setitimer` |
| SIGTERM | 15 | end | `kill PID`: please end |
| SIGURG | 16 | ignore | |
| SIGSTOP | 17 | stop | always stops; cannot be caught, blocked or ignored |
| SIGTSTP | 18 | stop | Ctrl+Z |
| SIGCONT | 19 | continue | `fg`, `bg`; also goes on with a stopped process when caught |
| SIGCHLD | 20 | ignore | a child ended, stopped or went on |
| SIGTTIN | 21 | stop | a background job read from its terminal |
| SIGTTOU | 22 | stop | a background job wrote to it (with `TOSTOP`) or changed it |
| SIGIO | 23 | ignore | |
| SIGXCPU, SIGXFSZ | 24, 25 | end* | |
| SIGVTALRM, SIGPROF | 26, 27 | end | |
| SIGWINCH | 28 | ignore | the terminal's size changed |
| SIGLOST | 29 | ignore | |
| SIGUSR1, SIGUSR2 | 30, 31 | end | for programs to use as they like |

\* "end and write a core file" in POSIX; LeptOS writes no core files, so
these just end the process.

## Programs

Everything is in `<signal.h>`, as on other POSIX systems:

```c
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

static volatile sig_atomic_t stop;

static void on_term(int sig)
{
    (void)sig;
    stop = 1;
}

int main(void)
{
    struct sigaction sa = { 0 };
    sa.sa_handler = on_term;
    sigaction(SIGTERM, &sa, NULL);      /* also SIGINT for Ctrl+C */
    while (!stop)
        sleep(1);                       /* the signal cuts this short */
    printf("cleaning up\n");
    return 0;
}
```

- **Actions.** `sigaction` (with `SA_SIGINFO` for a handler that takes a
  `siginfo_t`: who sent it, `si_pid`, `si_uid`, `si_code`; for SIGCHLD the
  child and its `si_status`; for a fault `si_addr`; `FPE_INTDIV` for a
  division by zero), `signal`,
  `SA_RESTART`, `SA_NODEFER`, `SA_RESETHAND`, `SA_NOCLDSTOP`,
  `SA_NOCLDWAIT`, `SA_ONSTACK` (the thread's `sigaltstack`; a new thread
  has none, a forked child keeps its parent's).
- **Sending.** `kill(pid, sig)`: a process; 0 your process group; -1
  every process you may signal (except init, the drivers and yourself);
  `-pgid` a group. `killpg`, `raise` (the calling thread),
  `pthread_kill` (any thread of your process). Signal 0 only checks that
  the process is there and that you may signal it.
- **Blocking.** `sigprocmask` and `pthread_sigmask` (the same thing: the
  calling thread's set), `sigpending`, `sigsuspend`, `pause`, and the set
  functions (`sigemptyset`, `sigaddset`, ...). A blocked signal waits
  until it is unblocked.
- **Waiting for one.** `sigwait`, `sigwaitinfo`, `sigtimedwait` take a
  blocked signal without a handler: block it in every thread, and let
  one thread wait for it.
- **Timers.** `alarm`, `ualarm`, `setitimer`/`getitimer` (`ITIMER_REAL`
  only), sending SIGALRM.
- **Ignored children.** A program that ignores SIGCHLD on purpose
  (`SIG_IGN`), or sets `SA_NOCLDWAIT`, need not wait: its children go by
  themselves, and `wait` says `ECHILD` when the last is over.
- **`abort`** ends the program by SIGABRT even if that is caught, ignored
  or blocked; a handler runs first.
- **Children.** `waitpid` with `WUNTRACED` reports a stopped child
  (`WIFSTOPPED`, `WSTOPSIG`), with `WCONTINUED` one that went on;
  `WIFSIGNALED` and `WTERMSIG` say which signal ended one.
- **Process groups and sessions.** `setpgid`, `getpgid`, `getpgrp`,
  `setsid`, `getsid`, `getppid`; `posix_spawn` attributes
  `POSIX_SPAWN_SETPGROUP`, `POSIX_SPAWN_SETSID`, `POSIX_SPAWN_SETSIGDEF`,
  `POSIX_SPAWN_SETSIGMASK`, and glibc's
  `posix_spawn_file_actions_addtcsetpgrp_np`.
- **Terminals.** `tcsetpgrp`, `tcgetpgrp`, `tcgetsid`, `ioctl`
  `TIOCSCTTY`, `TIOCNOTTY`, `TIOCSPGRP`, `TIOCGPGRP`, `TIOCGSID`; the
  `termios` flags `ISIG`, `NOFLSH`, `TOSTOP` and the keys `VINTR`,
  `VQUIT`, `VSUSP`.

### Interrupted calls

When a handler must run while its thread waits in a call (reading a pipe
or a terminal, `accept`, `sleep`, `waitpid`, `poll`, a futex, a message
to a server), the call is cut short: the handler runs, and the call
fails with `EINTR`. The handler may itself read, write and send messages:
its calls have buffers of their own, so the interrupted call's data stays
as it was (`src/user/lib/callbufs.h`). With `SA_RESTART` the C library
sends the call again instead, and the program sees nothing. `sleep` and
`nanosleep` (with the time left), `poll` and `select` give `EINTR` either
way, as POSIX has them. `waitpid` and `sem_wait` follow `SA_RESTART` too; a
child that has ended is always reported, whatever signals came with it.
Calls on files (`open`, `stat`, `close`, `read` and `write` of a file)
never fail with `EINTR`: no file server waits for long.

### What a new process gets

A child that `posix_spawn` starts keeps the signals its parent ignored
and the blocked set of the thread that started it; handled signals go
back to their defaults (there is nothing to run in the new program). It
starts in its parent's process group and session, unless the attributes
say otherwise. A new thread starts with its creator's blocked set.

### Threads

A signal sent to the process goes to one thread that does not block it:
the running one if it can, else one that can take it soon (running,
ready, or in a wait a signal cuts short), else any. If that thread ends
or blocks the signal before taking it, another is woken for it. If every
thread blocks it, it waits for the process until one unblocks it or calls
`sigwait`. A signal sent to a thread (`pthread_kill`, `raise`, a CPU
fault) waits for that thread only. The actions are the process's: a
signal whose action ends the process ends all of it, whichever thread
took it.

## How it works

### In the kernel

The kernel (`src/kernel/process/signal.c`) keeps, for each process, the
actions (`struct rat_sigaction`, set by `SYS_SIGACTION`), a set of pending
signals and the last `siginfo` of each; for each thread, its blocked set
and its own pending set. A set is a 64-bit mask: signal n is bit n - 1.

Default actions happen as the signal is sent, in the sender's context:

- **end**: the process is torn down there and then, as `SYS_KILL` does;
  its threads are dropped wherever they wait. Its parent's `waitpid`
  sees the signal (the wait status says which one).
- **stop**: the process is marked stopped; its threads stop on their
  next way back to user mode, and its parent gets SIGCHLD.
- **continue**: the process goes on (and its parent gets SIGCHLD).

Only a signal that runs a handler, or one the target blocks, waits as a
bit in the pending set. Pending signals are taken on every way back from
the kernel to user mode, after each interrupt and system call
(`signal_return_to_user`). To run a handler, the kernel writes a frame
below the thread's stack pointer (`struct rat_sigframe`: the
`rat_siginfo`, the registers as they were, the blocked set, the FPU state)
and changes the saved registers so the thread returns into the handler,
with the frame's return address pointing at the C library's restorer.
The restorer calls `SYS_SIGRETURN`, which puts everything back from the
frame. A handler may change the saved registers; the kernel checks them
before it uses them.

A thread that waits interruptibly (receive, a call no server has taken
yet, `accept`, futex, sleep, wait) is woken, and its system call returns
`RAT_EINTR`. A call a server has already taken is not cut off in the
middle: the kernel sends the server `RAT_MSG_CANCEL` (with the thread and
process), and the server decides. The pty service answers a waiting
read with `RAT_EINTR` at once, `lockd` a waiting lock, `audiod` a waiting
write, and `netd` a waiting accept, receive, send, connect, poll or ping
(a send says how much it had taken; a connect is given up, and the socket
can connect again). Others finish the call.

A CPU fault in user mode (`#DE`, `#UD`, `#GP`, `#PF`, ...) becomes
SIGFPE, SIGILL, SIGSEGV or SIGBUS for the faulting thread. With a handler,
it runs; without one, the process ends as before (with the fault in the
log).

System calls: `SYS_SIGACTION`, `SYS_SIGPROCMASK`, `SYS_SIGPENDING`,
`SYS_SIGSUSPEND`, `SYS_SIGRETURN`, `SYS_SIGSEND` (a process, or a group
for pid ≤ 0), `SYS_ITIMER` (SIGALRM), `SYS_SIGWAIT`, and `SYS_PROCCTL`
for process groups, sessions, the parent, a suspended child's signals
(what `posix_spawn`'s attributes use) and `RAT_PROC_TKILL` (a thread).
`rat/abi.h` and `rat/signal.h` describe each.

### Process groups and sessions

Each process has a process group (pgid) and a session (sid). A group is
a shell's job: the processes of one pipeline. A session is the groups
of one login or one terminal window. A child starts in its parent's
group and session. `setpgid` moves a process into another group of its
session (or a new one); `setsid` makes a new session led by the caller.
A process may join a group whose processes have all ended if one of them
is still an unwaited child of its own (a pipeline's quick first command),
as a Unix zombie keeps its group.

### Terminals

The pty service (`ptyd`) keeps, for each terminal, its session and the
group in front (`rat/pty.h`, "Job control"). The terminal window starts
its program as the leader of a new session and gives it the terminal. Then:

- With `ISIG` (on by default), Ctrl+C, Ctrl+\ and Ctrl+Z send SIGINT,
  SIGQUIT and SIGTSTP to the group in front, and throw away unread input
  (unless `NOFLSH`); a resize sends it SIGWINCH.
- A process of the session that is not in front (a background job) and
  reads from the terminal is answered `RAT_EBACKGROUND`. The C library
  then sends SIGTTIN to its group, which stops it until `fg` brings it in
  front. If it ignores or blocks SIGTTIN, the read fails with `EIO`.
  Writing (with `TOSTOP`) and changing the terminal's settings go the
  same way with SIGTTOU.
- When the window closes (the last master end), the session leader and
  the group in front get SIGHUP.

### The shell

The shell (`src/user/apps/sh`) does job control when it is interactive on
a terminal of its own session. It puts itself in a group of its own, in
front, and ignores SIGINT, SIGQUIT, SIGTSTP, SIGTTIN and SIGTTOU. Each
pipeline it starts is a group: the first process leads it, the others
join it (`POSIX_SPAWN_SETPGROUP`), and the children get those signals
back at their defaults (`POSIX_SPAWN_SETSIGDEF`). A pipeline in front gets
the terminal before it runs (`posix_spawn_file_actions_addtcsetpgrp_np`),
so it never reads before it is in front. The shell waits with
`WUNTRACED`: when the job stops, it keeps it in its table, saves the
terminal's settings, and takes the terminal back. `fg` puts the job in
front again with its settings and sends SIGCONT to its group; `bg` only
sends SIGCONT.

A program started with `sudo` is a child of the sudo service, not of the
shell. The service puts it into the session and group of the `sudo` command
before it runs (`RAT_PROC_JOIN`, root only), so it is part of the shell's
job: Ctrl+C and Ctrl+Z reach it, and `sudo sh` can take the terminal. SIGCONT
may go to any process of the sender's session, whoever runs it: `fg`
continues a stopped root program.

`trap` sets commands for signals. Their handlers only note that the
signal came; the shell runs the command between commands, which is safe.

## What is not there

- No core files.
- No queued real-time signals (`SIGRTMIN`..., `sigqueue`): a signal that
  is already pending is not queued twice.
- `ITIMER_VIRTUAL` and `ITIMER_PROF` are not kept.
- A process group whose leader's parent has gone is not treated as an
  "orphaned" group: when the shell ends, it sends SIGHUP and SIGCONT to
  its stopped jobs itself.
- The simulator (`docs/devkit.md`) has no signals.

## Tests

`sigtest` (the kernel's side), `posixtest` (sections 1b4 to 1b7 and 13b:
the C library, groups, terminals and job control, signals and threads)
and `shtest` (`trap`, `kill %1`) are boot tests (GRUB: Tests > Boot
tests).
