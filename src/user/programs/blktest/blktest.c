/*
 * blktest - checks the block driver: info, write, read back, and a read
 * past the end of the device, which must be refused.
 *
 * The drive holds a filesystem, so the test uses the last block (far from
 * the metadata at the start), saves it first and puts it back at the end.
 * It must run before the filesystem server starts.
 */

#include "rat.h"
#include <rat/block.h>

static struct {
    struct block_request rq;
    uint8_t data[BLOCK_SIZE];
} write_req;

static struct {
    struct block_reply rp;
    uint8_t data[BLOCK_SIZE];
} read_reply;

static uint8_t saved[BLOCK_SIZE];

static uint64_t drive;

static int read_block(uint64_t n, uint8_t *out)
{
    struct block_request rd = { .op = BLOCK_READ, .count = 1, .first = n };
    int64_t got = sys_call(drive, &rd, sizeof(rd), &read_reply, sizeof(read_reply));
    if (got != (int64_t)sizeof(read_reply) || read_reply.rp.status != 0)
        return -1;
    memcpy(out, read_reply.data, BLOCK_SIZE);
    return 0;
}

static int write_block(uint64_t n, const uint8_t *in)
{
    write_req.rq = (struct block_request){ .op = BLOCK_WRITE, .count = 1, .first = n };
    memcpy(write_req.data, in, BLOCK_SIZE);
    struct block_reply wr;
    if (sys_call(drive, &write_req, sizeof(write_req), &wr, sizeof(wr)) < 0 || wr.status != 0)
        return -1;
    return 0;
}

int main(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;

    int64_t d = sys_lookup("drive");
    for (int tries = 0; d < 0 && tries < 100; tries++) {
        sys_sleep(10);
        d = sys_lookup("drive");
    }
    if (d < 0) {
        print("no block driver\n");
        return 1;
    }
    drive = (uint64_t)d;

    /* 1. How big is it? */
    struct block_request info = { .op = BLOCK_INFO };
    struct block_reply info_reply;
    if (sys_call(drive, &info, sizeof(info), &info_reply, sizeof(info_reply)) < 0 ||
        info_reply.status != 0 || info_reply.block_count == 0) {
        print("BLOCK_INFO failed\n");
        return 2;
    }
    uint64_t test_block = info_reply.block_count - 1;

    /* 2. Save the block, write a pattern, read it back, restore. The 512
          bytes travel through the kernel's copy between address spaces. */
    uint8_t pattern[BLOCK_SIZE], back[BLOCK_SIZE];
    for (int i = 0; i < BLOCK_SIZE; i++)
        pattern[i] = (uint8_t)(i * 7 + 3);
    if (read_block(test_block, saved) < 0 || write_block(test_block, pattern) < 0 ||
        read_block(test_block, back) < 0) {
        print("block I/O failed\n");
        return 3;
    }
    int match = memcmp(pattern, back, BLOCK_SIZE) == 0;
    if (write_block(test_block, saved) < 0) {
        print("could not restore the block\n");
        return 4;
    }
    if (!match) {
        print("read back does not match\n");
        return 5;
    }

    /* 3. A block past the end must be refused, not read. */
    struct block_request bad = { .op = BLOCK_READ, .count = 1, .first = info_reply.block_count };
    struct block_reply bad_reply;
    sys_call(drive, &bad, sizeof(bad), &bad_reply, sizeof(bad_reply));
    if (bad_reply.status != RAT_EINVAL) {
        print("a read past the end was not refused!\n");
        return 6;
    }

    rat_printf("drive has %lu blocks; block %lu written, read back (match) and restored; "
               "read past the end refused (%ld)\n",
               info_reply.block_count, test_block, bad_reply.status);
    return 0;
}
