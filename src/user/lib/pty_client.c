#include "pty_client.h"
#include "callbufs.h"
#include "rat.h"

static int64_t pty_pid = -1;

/* Each thread's own in libc.so, and a signal handler's (callbufs.h). */
struct pty_buffers {
    struct {
        struct pty_request rq;
        uint8_t data[PTY_DATA_MAX];
    } req_;
    struct {
        struct pty_reply rp;
        uint8_t data[PTY_DATA_MAX];
    } rep_;
};
CALL_BUFFERS(buffers, struct pty_buffers)
#define req (buffers()->req_)
#define rep (buffers()->rep_)

/* Find the service; it may still be starting up. */
static int64_t connect(void)
{
    for (int tries = 0; pty_pid < 0 && tries < 300; tries++) {
        pty_pid = sys_lookup("pty");
        if (pty_pid < 0)
            sys_sleep(10);
    }
    return pty_pid;
}

/* posix/signal.c's SA_RESTART answer (see lib/fs.c). */
#ifndef RAT_SIM
__attribute__((weak, visibility("hidden"))) int (*rat_restart_hook)(void);
#define restartable(n) ((n) == RAT_EINTR && rat_restart_hook && rat_restart_hook())
#else
#define restartable(n) 0                /* the simulator has no signals */
#endif

static int64_t transact(uint32_t op, uint32_t handle, size_t data_len)
{
    if (connect() < 0)
        return RAT_ENOENT;
    req.rq.op = op;
    req.rq.handle = handle;
    /* RAT_EINTR: from the kernel (the call was still queued) or from the
       service (a read that waited, when a handler must run): sent again
       if the handler asked for SA_RESTART. The calls that never wait there
       are sent again always: nobody asks a close() whether it happened. */
    int waits = op == PTY_READ || op == PTY_WRITE || op == PTY_FIFO;
    (void)waits;                        /* (the simulator has no signals) */
    for (;;) {
        int64_t n = sys_call((uint64_t)pty_pid, &req, sizeof(req.rq) + data_len, &rep, sizeof(rep));
        if (n >= 0 && n < (int64_t)sizeof(rep.rp))
            return RAT_EIO;
        int64_t r = n < 0 ? n : rep.rp.status;
        if (waits ? !restartable(r) : r != RAT_EINTR)
            return r;
    }
}

int64_t pty_create(uint32_t *master, uint32_t *slave)
{
    int64_t r = transact(PTY_CREATE, 0, 0);
    if (r >= 0) {
        *master = rep.rp.handle;
        *slave = rep.rp.handle2;
    }
    return r;
}

int64_t pty_pipe(uint32_t *read_end, uint32_t *write_end)
{
    int64_t r = transact(PTY_PIPE, 0, 0);
    if (r >= 0) {
        *read_end = rep.rp.handle;
        *write_end = rep.rp.handle2;
    }
    return r;
}

int64_t pty_fifo(uint64_t volume, uint64_t inode, int write, int nowait, uint32_t *end)
{
    req.rq.volume = volume;
    req.rq.inode = inode;
    req.rq.flags = (write ? PTY_FIFO_WRITE : 0) | (nowait ? PTY_NOWAIT : 0);
    int64_t r = transact(PTY_FIFO, 0, 0);
    req.rq.flags = 0;
    if (r >= 0)
        *end = rep.rp.handle;
    return r;
}

int64_t pty_read(uint32_t handle, void *buf, size_t len)
{
    req.rq.length = (uint32_t)(len < PTY_DATA_MAX ? len : PTY_DATA_MAX);
    int64_t r = transact(PTY_READ, handle, 0);
    if (r > 0)
        memcpy(buf, rep.data, (size_t)r);
    return r;
}

uint32_t pty_last_winch(void)
{
    return rep.rp.winch;
}

static int64_t read_flags(uint32_t handle, void *buf, size_t len, uint32_t flags)
{
    req.rq.flags = flags;
    int64_t r = pty_read(handle, buf, len);
    req.rq.flags = 0;
    return r;
}

int64_t pty_read_nowait(uint32_t handle, void *buf, size_t len)
{
    return read_flags(handle, buf, len, PTY_NOWAIT);
}

int64_t pty_read_poll(uint32_t handle, void *buf, size_t len)
{
    return read_flags(handle, buf, len, PTY_NOWAIT | PTY_POLL);
}

int64_t pty_can_write(uint32_t handle)
{
    return pty_write_flags(handle, NULL, 0, PTY_NOWAIT);
}

int64_t pty_write(uint32_t handle, const void *buf, size_t len)
{
    return pty_write_flags(handle, buf, len, 0);
}

int64_t pty_write_flags(uint32_t handle, const void *buf, size_t len, uint32_t flags)
{
    size_t done = 0;
    req.rq.flags = flags;
    while (done < len || len == 0) {
        size_t chunk = len - done < PTY_DATA_MAX ? len - done : PTY_DATA_MAX;
        req.rq.length = (uint32_t)chunk;
        if (chunk)
            memcpy(req.data, (const uint8_t *)buf + done, chunk);
        int64_t r = transact(PTY_WRITE, handle, chunk);
        if (r < 0) {
            req.rq.flags = 0;
            return done ? (int64_t)done : r;
        }
        done += (size_t)r;
        if (len == 0 || r == 0)
            break;
    }
    req.rq.flags = 0;
    return (int64_t)done;
}

int64_t pty_getattr(uint32_t handle, struct pty_attr *attr)
{
    int64_t r = transact(PTY_GETATTR, handle, 0);
    if (r >= 0)
        *attr = rep.rp.attr;
    return r;
}

int64_t pty_setattr(uint32_t handle, const struct pty_attr *attr)
{
    return pty_setattr_flags(handle, attr, 0);
}

int64_t pty_setattr_flags(uint32_t handle, const struct pty_attr *attr, uint32_t flags)
{
    req.rq.attr = *attr;
    req.rq.flags = flags;
    int64_t r = transact(PTY_SETATTR, handle, 0);
    req.rq.flags = 0;
    return r;
}

int64_t pty_ctl(uint32_t op, uint32_t handle, uint64_t pid, uint32_t flags)
{
    req.rq.pid = pid;
    req.rq.flags = flags;
    int64_t r = transact(op, handle, 0);
    req.rq.flags = 0;
    return r;
}

int64_t pty_grant(uint32_t handle, uint64_t pid)
{
    req.rq.pid = pid;
    return transact(PTY_GRANT, handle, 0);
}

int64_t pty_close(uint32_t handle)
{
    return transact(PTY_CLOSE, handle, 0);
}

int64_t pty_notify(uint32_t handle)
{
    return transact(PTY_NOTIFY, handle, 0);
}
