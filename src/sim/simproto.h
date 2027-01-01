#pragma once

/*
 * The LeptOS simulator: how a host program's system calls reach simkernel.
 *
 * Each thread of a simulated program has its own connection to simkernel
 * (a Unix socket now; a named pipe on Windows, S6), so one thread blocked in
 * call or receive never holds up another, as on LeptOS. On it, the thread
 * sends one request and reads its response, then the next: a request is a
 * header with up to four numbers and `len` bytes after it, a response the
 * result, four numbers and `len` bytes.
 *
 * The operations are the LeptOS system call numbers (rat/abi.h) for the
 * calls simkernel does; the client library (ratsim.c) does the rest itself
 * (clock, sleep, mmap, futexes, random bytes). Two more say hello.
 */

#include <stdint.h>
#include <rat/abi.h>

/* The first request on a connection. HELLO opens a process: the one
   simkernel started (it finds it by the host pid) or, if it did not, a new
   one. HELLO_THREAD adds a thread to the caller's process: a[0] = its pid.
   a[1] = the caller's host pid, for a host that cannot tell simkernel whose
   connection it is (simhost.h, host_peer_pid). The payload is the program's
   name. The response: result = the pid,
   out = tid, uid | gid << 32, the boot time (host monotonic ns). */
#define SIM_HELLO        100
#define SIM_HELLO_THREAD 101

/* The environment variables a simulated program finds simkernel by. */
#define SIM_ENV_SOCKET "LEPTOS_SIM_SOCK"

struct sim_request {
    uint32_t op;            /* SYS_* or SIM_* */
    uint32_t len;           /* payload bytes after the header */
    uint64_t a[4];
};

struct sim_response {
    int64_t  result;        /* the system call's result */
    uint32_t len;           /* payload bytes after the header */
    uint32_t pad;
    uint64_t out[4];        /* more results (lengths, ids, credentials) */
};

/*
 * The requests, with what the a[] and the payload carry:
 *
 * SYS_EXIT      a0 code                       (before the host exit)
 * SYS_WRITE     payload: the text             -> bytes
 * SYS_SEND      a0 pid, payload: rat_message
 * SYS_RECEIVE   a0 timeout (RAT_RECEIVE_POLL) -> sender, payload: rat_message
 * SYS_REGISTER, SYS_LOOKUP  payload: the name (no 0)
 * SYS_CALL      a0 server, a1 reply room, payload: request -> payload: reply
 * SYS_ACCEPT    a0 room, a1 flags, a2 timeout -> client, out0 full length,
 *               out1 uid | gid << 32, payload: the request (cut to room)
 * SYS_REPLY     a0 client, payload: reply
 * SYS_SPAWN     a0 flags, a1 uid | gid << 32, a2 args_size, a3 argc | envc << 32;
 *               payload: name[16], args block, the program image
 * SYS_WAIT      a0 pid, a1 flags
 * SYS_SHM_CREATE a0 size           -> id, out0 size, payload: host object name
 * SYS_SHM_GRANT a0 id, a1 pid, a2 read-only
 * SYS_SHM_MAP   a0 id (| RAT_SHM_WRITABLE) -> id, out0 size, out1 read-only,
 *               payload: host object name
 * SYS_SHM_UNMAP a0 id              (the client unmapped it)
 * SYS_WATCH, SYS_RESUME, SYS_KILL, SYS_DETACH, SYS_PARENT  a0 pid
 * SYS_GETCRED, SYS_SETCRED a0 uid, a1 gid
 * SYS_PROCSTAT  a0 max (records)   -> count, out0 total, payload: records,
 *               then the totals (struct sim_procstat_totals)
 * SYS_POWER     a0 action
 * SYS_KLOG_READ a0 offset, a1 length -> bytes, out0 next, out1 lost, payload
 * SYS_KLOG_SUBSCRIBE
 */

struct sim_procstat_totals {
    uint64_t uptime_ns, mem_total_kib, mem_free_kib, ticks, idle_ticks, tick_hz;
};

/* Largest payload: a spawn with the biggest program LeptOS loads. */
#define SIM_PAYLOAD_MAX ((uint64_t)16 << 20 | 8192)
