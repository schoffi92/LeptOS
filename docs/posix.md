# POSIX on LeptOS: what is there, what is missing

LeptOS's C library is newlib with LeptOS's own POSIX layer
(`src/user/posix`), shipped as `/lib/libc.so`. This document lists what
that layer does not do yet, and ranks what would matter most to add.

The lists come from `libc.so`'s exported symbols, the POSIX layer's
sources and the other documents (`threads.md`, `signals.md`,
`shell.md`), as of 2026-12-24. Every interface of POSIX.1-1990 (IEEE
1003.1-1990) is there, checked by the boot test `p90test` (below,
"POSIX.1-1990"); what is missing is from the later editions.

## What is there

For a picture of the whole:

- **Programs and processes:** `posix_spawn` and `posix_spawnp`, `system`,
  `popen`, `wait`, `waitpid`, process groups and sessions, `getpwnam` and
  the other user lookups, `setuid`, `setgid`, `seteuid`, `setegid`
  (real, effective and saved IDs) and set-user-ID programs.
- **Files:** `open`, `read`, `write`, `stat`, `opendir`, pipes, symbolic
  links, `chmod`, `chown`, `lchown`, `truncate`, `statvfs`, `realpath`,
  `umask`, `utimes`, `futimens`.
- **Standard output** is written line by line to a terminal, and in blocks
  of 4 KB into a file or a pipe, as everywhere. A program whose lines
  another one waits for calls `fflush(stdout)`, or `setvbuf` with `_IOLBF`.
- **Memory:** `mmap` (anonymous, private or shared with the children
  `fork` makes, and private file mappings), `mprotect`, `munmap`.
- **Threads** (`threads.md`): `pthread` threads, mutexes, condition
  variables, read-write locks, barriers, spinlocks, keys, `pthread_once`,
  unnamed semaphores.
- **Signals** (`signals.md`): `sigaction`, masks per thread, `kill`,
  `setitimer`, `alarm`, `sigtimedwait`, `sigwaitinfo`, job control on
  terminals.
- **Terminals:** `tcgetattr` and the other termios calls (line speeds
  are stored and reported; `tcflush` drops typed input), `openpty`,
  `isatty`, `tcsetpgrp`; `/dev/tty` opens the controlling terminal
  (`ctermid`), which `ttyname` names. Other ptys have no path.
- **Network:** IPv4 TCP and UDP sockets, `select`, `poll`,
  `getaddrinfo`.
- **Processes:** `fork` (copy-on-write) and the `exec` family,
  real, effective and saved IDs, set-user-ID programs (root volume only).
- **Files, more:** `fcntl` record locks, FIFOs (`mkfifo`), `cpio` and
  `tar` in the 1990 formats.
- **Others:** `dlopen`, `iconv`, `glob`, `fnmatch`, `regcomp`,
  `setlocale`, `newlocale`, `strptime`.

## What is missing

### Processes

- `vfork` is not there. Programs start programs with `posix_spawn`
  (`shell.md`, "How it works"); `fork` and the `exec` family work
  (below, "POSIX.1-1990").
- In the simulator, `posix_spawn` refuses any attributes
  (`posix_spawnattr_t`) with `ENOSYS`; on LeptOS the process group, the
  session, the signal mask and the signal defaults work. No scheduling
  attributes, no `addchdir` file action.
- `waitid`, `wait3`, `wait4`.
- `getrlimit` and `setrlimit`.
- `nice`, `getpriority`, `setpriority`, `sched_setaffinity`.
- `setreuid`, `setregid`, `setgroups`, `initgroups`, `getgrouplist`:
  there are no supplementary groups (`getgroups` returns none).
  (`seteuid` and `setegid` work.)
- `getlogin_r`, `getgrnam_r`, `getgrgid_r` (`getpwnam_r` and
  `getpwuid_r` are there), and walking the databases (`getpwent`, `getgrent` and
  their set and end calls).
- `chroot`, `ptrace`.
- `getcontext`, `makecontext`, `swapcontext`.

### Files and file systems

- The `*at` calls: `openat`, `fstatat`, `mkdirat`, `unlinkat`,
  `renameat`, `linkat`, `symlinkat`, `readlinkat`, `faccessat`,
  `fchmodat`. There are no directory descriptors, so no `fchdir` either.
  `utimensat` takes only `AT_FDCWD` (or an absolute path), and follows
  links even with `AT_SYMLINK_NOFOLLOW`.
- `mknod`: no device nodes. (Named pipes work, on RatFS and ext2:
  `mkfifo`, below, "POSIX.1-1990".)
- File locks: `flock` and `lockf` (`fcntl`'s record locks work: below,
  "POSIX.1-1990").
- `fchmod`, `fchown`, `sync`, `posix_fadvise`, `posix_fallocate`, `confstr`,
  `dup3`, `pipe2`, `ftw`, `nftw`, `wordexp`.
- Hard links: ext2 has them; RatFS answers `EPERM`.
- `inotify`: no watching of files.

### Memory

- `mmap` of a file with `MAP_SHARED` and `PROT_WRITE` fails with
  `ENODEV`; there is no `msync`.
- `MAP_SHARED | MAP_ANONYMOUS`: at most 64 MiB each and about 60 in a
  process, always writable, never at an address of the program's choice, and
  `munmap` takes back whole ones only.
- Nothing is ever writable and executable at once (W^X): `mmap` and
  `mprotect` answer `EACCES` (see "Memory for JIT compilers", below).
- `mlock`, `memfd_create`, `mremap`.

### Sharing between processes

- `socketpair` fails with `EOPNOTSUPP`: there are no sockets but the
  network's. Two pipes do its work.
- No shared memory: `shm_open`, `shmget`.
- No message queues or System V semaphores: `mq_open`, `msgget`,
  `semget`.
- No synchronisation between processes: `PTHREAD_PROCESS_SHARED` gives
  `ENOTSUP`, `sem_init` with `pshared` and `sem_open` give `ENOSYS`.
  Futexes work within one process only.

### Threads

- Cancellation: `pthread_cancel` gives `ENOSYS`; the other cancellation
  calls do nothing.

### Signals and timers

- `getcontext`, `makecontext`, `swapcontext`.
- `sigqueue`.
- `timer_create`, `timer_settime` and the other per-process timers;
  `clock_nanosleep`.
- In the simulator there are no signals at all: `kill()` ends the
  process.

### Network

- `socket()` takes `AF_INET` only, with TCP or UDP: no IPv6
  (`AF_INET6`), no local sockets (`AF_UNIX`), no raw sockets.
- `getifaddrs`, `if_nametoindex`, `getprotobyname`.
- `epoll`, `pselect`, `ppoll`, `eventfd`, `signalfd`, `timerfd`.

### Terminals

- `posix_openpt`, `grantpt`, `unlockpt`, `ptsname`, `forkpty`.
  `openpty` is there.
- `ioctl` knows only the requests programs ask of terminals and pipes.

### Others

- `syslog`, `crypt`, `catopen` (gettext instead, `localization.md`),
  `dladdr`.

### The shell

Next to bash: no aliases, `[[ ]]`, arrays, `${X/a/b}`, brace
expansion, process substitution, `select` or `history` as a command
(`shell.md`, "Not here").

## What would matter most

Ranked by how much software each one unblocks, and what it costs. Most of
the first group fits LeptOS's design as it is.

### Crucial

| Feature | Who needs it | Cost |
|---|---|---|
| File locks: `flock` (`fcntl`'s record locks are done: `lockd`) | Lock files of many tools; SQLite uses `fcntl`'s, which work | Small: `lockd` holds whole-file locks too |
| The `*at` calls and directory descriptors (`openat`, `fstatat`, `unlinkat`, `mkdirat`, `renameat`, `fdopendir`, `fchdir`) | gnulib (GNU coreutils, findutils, tar, diffutils), libarchive, glib, Python's `os` and `shutil` | Small, in the POSIX layer only: a directory descriptor remembers its path, and each `*at` call joins it with the name. Less safe against races than the real thing, but programs run unchanged |
| `getrlimit`, `setrlimit` | Many programs read `RLIMIT_NOFILE` and `RLIMIT_STACK`; configure scripts | Small: the limits can begin as fixed values saying what LeptOS allows |
| `AF_UNIX` sockets | Local IPC: ssh-agent, tmux, git's credential cache, Python's `multiprocessing`, D-Bus, database servers | Moderate: a socket service in the style of ptyd, names in the file system; stream sockets first, passing descriptors (`SCM_RIGHTS`) later |

### Important

| Feature | Who needs it | Cost |
|---|---|---|
| `MAP_SHARED` writable file mappings, `msync` | LMDB, some databases; SQLite's memory-mapped I/O | Moderate to large: the kernel and the file system services keep the pages in step |
| `posix_openpt`, `grantpt`, `unlockpt`, `ptsname` | Terminal emulators, tmux, expect, an SSH server | Small: ptyd is there |
| `waitid`, `wait4` | Build tools, test runners | Small |
| The `posix_spawn` attributes (process group, signal mask, signal defaults) | Every program that starts others: without `fork`, `posix_spawn` should do all POSIX lets it | Small to moderate |
| `fchown`, `pipe2`, `dup3`, `confstr`, `sync` | configure scripts, ported tools | Trivial |

### Nice to have

| Feature | Who needs it | Cost |
|---|---|---|
| IPv6 | The network itself, not porting | Large (the TCP/IP stack) |
| Shared memory and process-shared locks and semaphores | PostgreSQL, multi-process servers, SQLite's WAL mode | Large: futexes between processes |
| `timer_create`, `clock_nanosleep`, `epoll`, `inotify`, `eventfd` | Event loops (libuv, glib); most fall back on `poll` | Moderate each |

### Not worth it now

- `vfork`: `posix_spawn` (and now `fork` with `exec`) do its job.
- `ptrace`, `chroot`, System V IPC (`shmget`, `msgget`, `semget`),
  `pthread_cancel`: little of the software LeptOS would run needs them.

## Memory for JIT compilers

What a just-in-time compiler or a language runtime asks of the system
(the boot test `jittest` checks it; LuaJIT, in the DevKit's ports, uses it):

- **Address space without memory.** `mmap` makes its pages at once, as a
  rule, so a program learns there when memory is short. With `PROT_NONE`,
  `MAP_NORESERVE` or `MAP_FIXED`, without `PROT_WRITE`, or for more than
  256 MiB, it only reserves addresses (up to 4 TiB a call): a page's memory
  comes with its first use. If there is none left then, the program gets a
  `SIGSEGV`.
- **Opening and closing parts.** `mprotect` works on reserved pages and
  takes `PROT_NONE`, which keeps the contents. `mmap` with `MAP_FIXED`
  replaces what is there (`MAP_FIXED_NOREPLACE`: `EEXIST`), and `munmap`
  cuts holes.
- **Giving memory back.** `madvise(MADV_DONTNEED)`: the pages stay and read
  as zeros. Other advice is taken and ignored.
- **Code.** Write it, then `mprotect` the pages to `PROT_READ | PROT_EXEC`;
  back to `PROT_READ | PROT_WRITE` to change it. When threads must run code
  while another writes more, `jit_map_np` (LeptOS's, `<sys/mman.h>`) maps the
  same pages twice, once to write to and once to run from. Each mapping
  keeps to W^X; the kernel allows the second only to the process that made
  the memory.
- **Faults.** A `SIGSEGV` handler gets the address (`si_addr`) and, as its
  third argument, the registers (`<ucontext.h>`), which it may change.
  `sigaltstack` gives a thread a stack for handlers with `SA_ONSTACK`, so
  one can run after a stack overflow.

In the kernel this is one call, `SYS_VM` (`rat/abi.h`,
`src/kernel/process/vmarea.c`), a list of areas per process, and
`RAT_SHM_EXEC` for the second mapping. The simulator has none of it:
`mmap` with `PROT_NONE` gives plain memory there, and `jit_map_np` and
`sigaltstack` fail with `ENOSYS`.

## A possible POSIX phase

The crucial group, the pty calls and the trivial gaps would make about
six steps, half of them in the POSIX layer alone:

1. The trivial gaps: `fchown`, `pipe2`, `dup3`, `confstr`,
   `sync`, `waitid`, `wait4`.
2. Directory descriptors and the `*at` calls (user space).
3. `getrlimit` and `setrlimit`.
4. File locks: `flock` (`fcntl` record locks are done: P5).
5. `posix_openpt` and the pty calls; the `posix_spawn` attributes.
6. `AF_UNIX` stream sockets, then descriptor passing.

Each with checks in `posixtest`, as the other POSIX work has.

## POSIX.1-1990

Every interface of IEEE 1003.1-1990 (sections 3 to 10) is there. They
came as a phase of their own, step by step, each checked by the boot test
`p90test` (133 checks; `/apps/tests/bin/p90test`, run from
`tests.list`). Its own choices, where the standard leaves one:

| Where | LeptOS |
|---|---|
| `NGROUPS_MAX` | 16, but `getgroups` returns none: no supplementary groups |
| `_POSIX_SAVED_IDS` | yes; `_POSIX_JOB_CONTROL` yes; `_POSIX_CHOWN_RESTRICTED` yes |
| set-user-ID files | honoured on the root volume only |
| `O_RDWR` on a FIFO | refused (`EINVAL`) |
| `cuserid` | the effective user's name. Declared (with `L_cuserid`, 9) only for `_GNU_SOURCE` or an `_XOPEN_SOURCE` before 600, as on glibc; names reach 31 bytes, so in a caller's buffer a longer one is cut to 8 (NULL: the whole name) |
| `gethostid` (XSI) | the first 8 hex digits of `/etc/machine-id`, the installation's ID ([install.md](install.md)): the same across boots and networks. No `sethostid` |
| `fork`, `exec` in the simulator | `ENOSYS` (its processes are the host's) |

The steps:

- **Done (P1):** `creat`, `getgroups`, `ctermid`, `ttyname`,
  `pathconf` and `fpathconf` (per filesystem: RatFS names are at most
  123 bytes and it has no hard links, ext2 255 and 32000), the line speeds
  (`cfgetospeed` and friends), `tcdrain`, `tcflow`, `tcflush`,
  `tcsendbreak`, `sigsetjmp` and `siglongjmp`. `<unistd.h>` announces
  `_POSIX_VERSION` 199009 and `_POSIX_JOB_CONTROL`. `setjmp` and
  `longjmp` are LeptOS's own (`posix/sigjmp.asm`): newlib's x86-64
  `longjmp` made `setjmp` return 0 when given 0, where C wants 1.
- **Done (P2):** `fork`, copy-on-write. The kernel copies the process
  (`SYS_FORK`): every page it owns is shared with the child, writable
  ones read-only and marked copy-on-write (`PTE_COW`) in both, so the
  first write to one faults and gives the writer its own copy
  (`vmm_cow_fault`; a page nobody else uses any more just becomes
  writable). Pages carry a count of the address spaces using them
  (`pmm_share_page`). The kernel's own writes into a program (system
  call results, a service's reply) take the same path. Shared memory
  stays shared. Only the calling thread goes on in the child, with its
  registers, FPU state, blocked signals and the signal handlers. The
  child waits, suspended, while the C library grants it every open file
  and terminal (in-memory pipes move to the pty service first), then
  runs. `pthread_atfork` handlers run. `fork` holds the C library's locks
  (malloc's, the environment's, the list of streams) while it copies, so
  the child never finds one taken by a thread it does not have. Not inherited: sockets and
  directory streams. Drivers may not fork.
- **Done (P3):** open file descriptions shared after `fork`. At a
  process's first `fork` (or before its first thread starts) its table of
  descriptions moves into a page of shared memory, which stays shared with
  the child: parent and child
  move one offset and see one set of flags (`O_APPEND`, `O_NONBLOCK`).
  The count of descriptors in a description covers every process and
  changes atomically; each process closes its own copy of the handle
  when its last descriptor for it goes, and the slot is freed when the
  count reaches 0 everywhere. Only the process that moved a table adds
  to it: a child's new opens go into a table of its own. A process that
  ends through `_exit` gives its references back; one killed by a signal
  cannot, and its slots stay taken: a table that fills up that way is
  replaced by a new one.
- **Done (2026-12-28):** `posix_spawn` shares them too, for files, so in
  `( a; b ) > file` b writes after a. The first spawn that passes on an
  open file moves the table, as `fork` does, and the kernel maps the page
  into the child at the same address (`RAT_SPAWN_KEEP`). A child started
  as another user gets a copy of the offset instead (it could write to
  the table), and so does every child in the simulator: there, several
  programs writing to one redirected file still overwrite each other
  (use `>>`).
- **Done (P4):** the `exec` family: `execve`, `execv`, `execvp`,
  `execl`, `execle`, `execlp`. The kernel (`SYS_EXEC`) builds the new
  address space completely before it lets go of the old one, so a failed
  `exec` returns with the caller as it was. Then the other threads end,
  caught signals go back to their defaults (ignored ones stay ignored, the
  blocked set and pending signals stay), and the program starts in the
  calling thread with the same pid, parent, group, session and identity.
  The C library loads the file as for `posix_spawn` and runs `#!`
  scripts. Descriptors not marked close-on-exec stay open; one shared
  with other processes since a `fork` stays shared, because the kernel
  keeps the page of its table mapped where it was. The new program closes
  the handles of the descriptors left out at startup. `execvp` and
  `execlp` search `PATH` (`/bin` when it is not set), then a pack's
  command of the same name, and run a file without `#!` that is not a
  program with `/bin/sh`. Sockets do not survive `exec`; their
  connections stay open until the process ends.
- **Done (P5):** `fcntl` record locks: `F_GETLK`, `F_SETLK`, `F_SETLKW`.
  A service of their own, `lockd` (a boot module, like `ptyd`), holds
  every lock: an owner process, a file (its volume and inode; `st_dev` is
  now the volume's server), a kind and a byte range. Read locks share, a
  write lock shares with nobody; a process's own locks never get in its
  way, and a lock over them replaces them, splitting or merging ranges.
  `F_SETLK` in the way says `EAGAIN`; `F_SETLKW` waits, says `EDEADLK`
  when the owner in the way waits, directly or through others, for one of
  the caller's locks, and `EINTR` when a signal's handler must run.
  Closing any of a process's descriptors for a file releases all its
  locks on the file, and so does its end; a forked child has none, `exec`
  keeps them. `lockd` keeps up to 1024 locks; past that `ENOLCK`. In the
  simulator there is no `lockd`: `ENOLCK`.
- **Done (P6):** FIFOs. `mkfifo` (the function and the command) makes a
  named pipe on a RatFS volume (a new inode type; RatFS version 10, which
  a version 9 volume becomes when mounted to write) or an ext2 one. The
  file only names the pipe: opening it, the C library asks the pty
  service for an end of the pipe that service keeps for that file, and
  the bytes go through it as through any pipe of `ptyd`. Whoever opens
  first waits for the other side: a reader for a writer, a writer for a
  reader. With `O_NONBLOCK` a reader opens at once and a writer with no
  reader gets `ENXIO`. `O_RDWR`, which POSIX leaves undefined, is
  refused with `EINVAL`. A signal ends a waiting open (`EINTR`). The pipe
  and what is still in it go when the last end closes. `fsck.ratfs` knows
  the new type (and clears a FIFO that holds data). The simulator's
  filesystem has no FIFOs: `EINVAL`.
- **Done (P7):** real, effective and saved user and group IDs, in the
  kernel (`_POSIX_SAVED_IDS`). The effective ones are what every check
  uses: services learn them with each call, as before. `getuid` and
  `getgid` give the real ones, `geteuid` and `getegid` the effective ones.
  `setuid` as root sets all three, for good; others may set the effective
  ID to their real or saved one, so a set-user-ID program can put its
  owner's rights aside and take them back (`seteuid` and `setegid` too).
  Signals: a process may signal another when its real or effective user
  ID is the other's real or saved one. Set-user-ID and set-group-ID
  files: the kernel reads no files, so before running a file with a set-ID
  bit, `exec` and `posix_spawn` ask a root service, `setidd` (a boot
  module). It opens the file itself and checks that it is a regular file
  with a set-ID bit, that it is on the root volume (never a USB stick, a
  CD, `/mnt` or a pack: a built-in "nosuid"), and that the caller may
  execute it and reach it (search permission on every directory of the
  path, and of where its symbolic links lead). It then reads it into
  shared memory the caller may only read, and tells the kernel that the
  caller's next `exec` or spawn of exactly those bytes -- the whole file,
  mapped from its start -- runs with the file's owner (and group) as
  effective and saved IDs. The grant is for that one `exec`, whether it
  works or not. Elsewhere the bit is ignored and the program runs as
  usual. `#!` scripts are never set-ID. RatFS and ext2 keep the bits;
  `chown`, and a write by anyone but root, take them away.
  A program started set-ID has its caller's environment, so the kernel
  marks it (`rat_ids.secure`, as Linux's `AT_SECURE`) and its start-up
  believes none of the POSIX layer's own variables there: no `RAT_DROP`
  (writes at addresses the caller names), `RAT_FDS`'s shared descriptions
  taken as private copies, no `RAT_EXE` for `ld.so` (only `/lib`'s
  libraries). `issetugid` says whether the real and effective IDs differ,
  or the program was started set-ID. The simulator has one identity per
  process.
- **Done (P8):** data interchange (section 10). `cpio` writes, lists and
  reads the 1990 format (`odc`: 76-byte headers of octal ASCII, magic
  `070707`, the entry `TRAILER!!!` at the end): files, directories,
  symbolic links and FIFOs, owners kept by root, names with `..`
  refused. `tar` already wrote the 1990 `ustar` format; `p90test` checks
  its magic, version and checksum as section 10.1.1 has them. `p90test`
  also takes the address of every function of sections 3 to 9 (it would
  not link with one missing) and checks the constants of `<tar.h>`,
  `<cpio.h>` and `<limits.h>`, whose `_POSIX_*` minimums newlib left out:
  LeptOS's `<limits.h>` adds them.
