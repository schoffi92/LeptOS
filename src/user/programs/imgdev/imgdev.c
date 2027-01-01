/*
 * imgdev - a disc image file served as a read-only block device.
 *
 *   imgdev <file> <name>
 *
 * The file's bytes are the device's 512-byte blocks (a partial last block
 * reads as zeros past the end), so a filesystem server can be started on
 * <name> as on a drive:  isofs <name> iso-<name>  mounts an .iso made by
 * mkiso at /mnt/<its label>, before it is burned.
 *
 * Read-only: BLOCK_WRITE is RAT_EROFS. BLOCK_CLAIM is granted (isofs
 * claims its device) and BLOCK_EJECT ends imgdev: the filesystem on it
 * ends with it, as with a disc taken out. Like every block device, only
 * root may read it (lib/block's rule); BLOCK_INFO is anyone's.
 *
 * The file is opened once, by whoever started imgdev; if it changes while
 * it is served, the device changes under the filesystem: do not.
 */

#include "rat.h"
#include "fs.h"
#include <rat/block.h>

static uint8_t request_buf[sizeof(struct block_request) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
static uint8_t reply_buf[sizeof(struct block_reply) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];

static uint32_t handle;
static uint64_t file_size, block_count;
static uint64_t owner;                  /* the process that claimed it; 0: none */

static int range_ok(uint64_t first, uint32_t count)
{
    return count >= 1 && count <= BLOCK_MAX_PER_REQUEST &&
           first < block_count && count <= block_count - first;
}

/* count blocks from `first` into out: 0, or a negative error. */
static int64_t read_blocks(uint64_t first, uint32_t count, uint8_t *out)
{
    uint64_t at = first * BLOCK_SIZE, want = (uint64_t)count * BLOCK_SIZE;
    memset(out, 0, want);
    if (at + want > file_size)
        want = file_size - at;          /* the last block's tail: zeros */
    uint64_t done = 0;
    while (done < want) {
        uint64_t piece = want - done < FS_DATA_MAX ? want - done : FS_DATA_MAX;
        int64_t n = fs_read(handle, at + done, out + done, piece);
        if (n <= 0)
            return n < 0 ? n : RAT_EIO;
        done += (uint64_t)n;
    }
    return 0;
}

int main(uint64_t arg0, uint64_t arg1)
{
    char **argv = (char **)arg1;
    if (arg0 != 3 || !argv) {
        print("usage: imgdev <file> <name>\n");
        return 1;
    }
    struct fs_stat st;
    int64_t h = fs_open(argv[1], FS_READ_ACCESS, 0, &st);
    if (h < 0) {
        rat_printf("imgdev: cannot open '%s' (%ld)\n", argv[1], h);
        return 2;
    }
    if (st.type != FS_TYPE_FILE || !st.size) {
        rat_printf("imgdev: '%s' is not a file with data in it\n", argv[1]);
        return 2;
    }
    handle = (uint32_t)h;
    file_size = st.size;
    block_count = (file_size + BLOCK_SIZE - 1) / BLOCK_SIZE;
    if (sys_register(argv[2]) < 0) {
        rat_printf("imgdev: cannot register the name '%s'\n", argv[2]);
        return 3;
    }
    rat_printf("imgdev: '%s' is %s, %lu KiB, read-only\n", argv[1], argv[2], file_size / 1024);

    for (;;) {
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_cred(request_buf, sizeof request_buf, &len, 1, &uid, &gid);
        if (client == RAT_EMSG) {       /* the claim's owner ended */
            struct rat_message msg;
            uint64_t pid;
            if (sys_receive(&msg) >= 0 && msg.sender == RAT_KERNEL_PID &&
                msg.type == RAT_MSG_EXITED) {
                memcpy(&pid, msg.data, sizeof pid);
                if (pid == owner)
                    owner = 0;
            }
            continue;
        }
        if (client < 0)
            continue;
        const struct block_request *rq = (const struct block_request *)request_buf;
        struct block_reply *rp = (struct block_reply *)reply_buf;
        uint64_t out = sizeof *rp;
        rp->status = 0;
        rp->block_count = block_count;
        if (block_refused(uid, request_buf, len)) {
            rp->status = RAT_EPERM;
        } else if (len < sizeof *rq) {
            rp->status = RAT_EINVAL;
        } else if (rq->op == BLOCK_INFO) {
            /* the size, above */
        } else if (rq->op == BLOCK_READ) {
            if (!range_ok(rq->first, rq->count))
                rp->status = RAT_EINVAL;
            else if ((rp->status = (int32_t)read_blocks(rq->first, rq->count,
                                                        (uint8_t *)(rp + 1))) == 0)
                out += (uint64_t)rq->count * BLOCK_SIZE;
        } else if (rq->op == BLOCK_WRITE) {
            rp->status = RAT_EROFS;
        } else if (rq->op == BLOCK_CLAIM) {
            if (owner && owner != (uint64_t)client)
                rp->status = RAT_EBUSY;
            else if (sys_watch((uint64_t)client) < 0)
                rp->status = RAT_EINVAL;
            else
                owner = (uint64_t)client;
        } else if (rq->op == BLOCK_RELEASE) {
            if (owner && owner != (uint64_t)client)
                rp->status = RAT_EPERM;
            else
                owner = 0;
        } else if (rq->op == BLOCK_EJECT) {
            sys_reply((uint64_t)client, rp, out);
            rat_printf("imgdev: %s ejected\n", argv[2]);
            fs_close(handle);
            return 0;
        } else {
            rp->status = RAT_EINVAL;
        }
        sys_reply((uint64_t)client, reply_buf, out);
    }
}
