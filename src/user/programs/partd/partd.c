/*
 * partd - serves GRUB's in-memory disk image as a block device.
 *
 * GRUB loads an MBR-partitioned disk image ("parts", made by mkpart) into
 * memory as a module; the kernel maps those pages into this process
 * (arg0 = where, arg1 = how many bytes), exactly as it does for blockd and
 * the virtual drive. partd serves the whole image, MBR and all, as the
 * block device "parts": a disk like the SATA disk ("disk"), only in RAM.
 * The partitions in it are served by diskpart, which reads any disk's MBR
 * ("diskpart parts 1 part1"; /kernel/launch.list).
 *
 * The image is a copy in RAM: writes last until the next reboot.
 */

#include "rat.h"
#include <rat/block.h>

static uint8_t *image;
static uint64_t image_sectors;      /* the whole image, in 512-byte sectors */

static uint8_t request_buf[sizeof(struct block_request) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
static uint8_t reply_buf[sizeof(struct block_reply) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];

static int range_ok(uint64_t first, uint32_t count)
{
    return count >= 1 && count <= BLOCK_MAX_PER_REQUEST &&
           first < image_sectors && count <= image_sectors - first;
}

static uint64_t handle(const struct block_request *rq, uint64_t len, struct block_reply *rp)
{
    rp->status = 0;
    rp->block_count = image_sectors;
    if (len < sizeof(*rq)) {
        rp->status = RAT_EINVAL;
        return sizeof(*rp);
    }
    uint64_t bytes = (uint64_t)rq->count * BLOCK_SIZE;
    uint64_t at = rq->first * BLOCK_SIZE;
    switch (rq->op) {
    case BLOCK_INFO:
        return sizeof(*rp);
    case BLOCK_READ:
        if (!range_ok(rq->first, rq->count)) {
            rp->status = RAT_EINVAL;
            return sizeof(*rp);
        }
        memcpy(rp + 1, image + at, bytes);
        return sizeof(*rp) + bytes;
    case BLOCK_WRITE:
        if (!range_ok(rq->first, rq->count) || len < sizeof(*rq) + bytes) {
            rp->status = RAT_EINVAL;
            return sizeof(*rp);
        }
        memcpy(image + at, rq + 1, bytes);
        return sizeof(*rp);
    default:
        rp->status = RAT_EINVAL;
        return sizeof(*rp);
    }
}

int main(uint64_t base, uint64_t size)
{
    image = (uint8_t *)base;
    image_sectors = size / BLOCK_SIZE;
    if (image_sectors == 0) {
        print("partd: an empty image; nothing to serve\n");
        return 1;
    }
    if (sys_register("parts") < 0) {
        print("partd: cannot register the name 'parts'\n");
        return 3;
    }
    rat_printf("partd: serving the in-memory disk image as 'parts' (%lu sectors)\n",
               image_sectors);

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
