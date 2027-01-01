/*
 * blockd - block driver for the virtual drive.
 *
 * GRUB loads drive.img into memory as a module; the kernel maps exactly
 * those pages into this process (arg0 = where, arg1 = how many bytes).
 * blockd serves them as 512-byte blocks to anyone who calls "drive".
 *
 * The drive is a copy in RAM: writes last until the next reboot.
 */

#include "rat.h"
#include <rat/block.h>

static uint8_t *disk;
static uint64_t block_count;

/* Room for the largest request and reply. */
static uint8_t request_buf[sizeof(struct block_request) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
static uint8_t reply_buf[sizeof(struct block_reply) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];

/* Every number in a request comes from a client and is checked:
   count in 1..BLOCK_MAX_PER_REQUEST, and the range inside the device.
   `count > block_count - first` instead of `first + count > block_count`,
   so a huge `first` cannot wrap around. */
static int range_ok(uint64_t first, uint32_t count)
{
    return count >= 1 && count <= BLOCK_MAX_PER_REQUEST &&
           first < block_count && count <= block_count - first;
}

/* Handle one request; returns the reply length. */
static uint64_t handle(const struct block_request *rq, uint64_t len, struct block_reply *rp)
{
    rp->status = 0;
    rp->block_count = block_count;
    if (len < sizeof(*rq)) {
        rp->status = RAT_EINVAL;
        return sizeof(*rp);
    }

    uint64_t bytes = (uint64_t)rq->count * BLOCK_SIZE;
    switch (rq->op) {
    case BLOCK_INFO:
        return sizeof(*rp);

    case BLOCK_READ:
        if (!range_ok(rq->first, rq->count)) {
            rp->status = RAT_EINVAL;
            return sizeof(*rp);
        }
        memcpy(rp + 1, disk + rq->first * BLOCK_SIZE, bytes);
        return sizeof(*rp) + bytes;

    case BLOCK_WRITE:
        if (!range_ok(rq->first, rq->count) || len < sizeof(*rq) + bytes) {
            rp->status = RAT_EINVAL;
            return sizeof(*rp);
        }
        memcpy(disk + rq->first * BLOCK_SIZE, rq + 1, bytes);
        return sizeof(*rp);

    default:
        rp->status = RAT_EINVAL;
        return sizeof(*rp);
    }
}

int main(uint64_t base, uint64_t size)
{
    disk = (uint8_t *)base;
    block_count = size / BLOCK_SIZE;

    if (sys_register("drive") < 0) {
        print("cannot register the name 'drive'\n");
        return 1;
    }
    rat_printf("virtual drive ready: %lu KiB, %lu blocks, mapped at %p\n",
               size / 1024, block_count, (void *)disk);

    for (;;) {
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_cred(request_buf, sizeof(request_buf), &len, 0, &uid, &gid);
        if (client < 0)
            continue;
        if (block_refused(uid, request_buf, len)) {
            struct block_reply no = { .status = RAT_EPERM };
            sys_reply((uint64_t)client, &no, sizeof no);
            continue;
        }
        uint64_t out = handle((const struct block_request *)request_buf, len,
                              (struct block_reply *)reply_buf);
        sys_reply((uint64_t)client, reply_buf, out);
    }
}
