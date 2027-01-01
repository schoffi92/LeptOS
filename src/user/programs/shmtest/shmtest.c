/*
 * shmtest - checks shared memory with two processes.
 *
 * Arguments: arg0 = role (1 = owner, 2 = user), arg1 = 1 for a read-only
 * grant (the user's write must then be stopped by the CPU).
 *
 *   user  -> owner   HELLO
 *   owner -> user    the object's id (but no permission yet)
 *   user             shm_map must fail with RAT_EPERM
 *   user  -> owner   PLEASE_GRANT
 *   owner            shm_grant(id, user)
 *   owner -> user    GRANTED
 *   user             map
 *   user  -> owner   MAPPED (a grant does not keep the object alive: the
 *                    owner keeps its own mapping until the user has one)
 *   user             check the owner's pattern, write a marker
 *   user  -> owner   DONE, and exit without unmapping (exit must clean up)
 *   owner            sees the marker, unmaps; then the object must be gone
 */

#include "rat.h"

#define SIZE   (64 * 1024)
#define MARKER 0x5241544B45524E4Cull     /* "RATKERNL" */

enum { HELLO = 1, OBJECT_ID, PLEASE_GRANT, GRANTED, MAPPED, DONE };

static uint8_t pattern(uint64_t i)
{
    return (uint8_t)(i * 7 + i / 4096);
}

static void send(uint64_t to, uint64_t type, uint64_t value)
{
    struct rat_message m = { .type = type };
    memcpy(m.data, &value, sizeof(value));
    sys_send(to, &m);
}

/* Wait for a message of this type; returns its value (and the sender). */
static uint64_t expect(uint64_t type, int64_t *from)
{
    for (;;) {
        struct rat_message m;
        int64_t f = sys_receive(&m);
        if (f > 0 && m.type == type) {
            if (from)
                *from = f;
            uint64_t value;
            memcpy(&value, m.data, sizeof(value));
            return value;
        }
    }
}

static int owner(int read_only)
{
    if (sys_register("shmowner") < 0)
        return 1;

    struct rat_shm shm;
    int64_t err = sys_shm_create(SIZE, &shm);
    if (err < 0) {
        rat_printf("shm_create failed (%ld)\n", err);
        return 2;
    }
    uint8_t *mem = (uint8_t *)shm.address;
    for (uint64_t i = 0; i < SIZE; i++)
        mem[i] = pattern(i);

    int64_t user;
    expect(HELLO, &user);
    send((uint64_t)user, OBJECT_ID, shm.id);            /* the id, but no grant yet */
    expect(PLEASE_GRANT, NULL);
    if ((err = sys_shm_grant(shm.id, (uint64_t)user, read_only)) < 0) {
        rat_printf("shm_grant failed (%ld)\n", err);
        return 3;
    }
    send((uint64_t)user, GRANTED, 0);
    rat_printf("created object %lu (%lu KiB at %p), granted %s to pid %ld\n",
               shm.id, shm.size / 1024, mem, read_only ? "read-only" : "read/write", user);

    /* A grant does not keep the object alive, only mappings do: stay
       mapped until the user has its own mapping. */
    expect(MAPPED, NULL);
    if (read_only)
        return 0;                       /* the user's write will be stopped */

    expect(DONE, NULL);
    uint64_t marker;
    memcpy(&marker, mem + SIZE - 8, 8);
    if (marker != MARKER) {
        print("the user's marker is not in our memory!\n");
        return 4;
    }

    /* The user has exited (it did not unmap: its exit had to). Once we
       unmap too, nobody maps the object any more and it must be gone. */
    sys_sleep(200);
    if ((err = sys_shm_unmap(shm.address)) < 0)
        return 5;
    int64_t again = sys_shm_map(shm.id);
    if (again != RAT_ENOENT) {
        rat_printf("the object still exists after its last mapping went away (%ld)\n", again);
        return 6;
    }
    rat_printf("the user's write arrived in our memory; after both mappings were gone "
               "the object was freed (map -> %ld)\n", again);
    return 0;
}

static int user(void)
{
    int64_t owner_pid = sys_lookup("shmowner");
    for (int tries = 0; owner_pid < 0 && tries < 100; tries++) {
        sys_sleep(10);
        owner_pid = sys_lookup("shmowner");
    }
    if (owner_pid < 0)
        return 1;

    send((uint64_t)owner_pid, HELLO, 0);
    uint64_t id = expect(OBJECT_ID, NULL);

    /* Knowing the number is not enough. */
    int64_t denied = sys_shm_map(id);
    if (denied != RAT_EPERM) {
        rat_printf("mapping without a grant was not refused (%ld)!\n", denied);
        return 2;
    }

    send((uint64_t)owner_pid, PLEASE_GRANT, 0);
    expect(GRANTED, NULL);
    int64_t addr = sys_shm_map(id);
    if (addr < 0) {
        rat_printf("shm_map after the grant failed (%ld)\n", addr);
        return 3;
    }
    send((uint64_t)owner_pid, MAPPED, 0);
    uint8_t *mem = (uint8_t *)addr;
    for (uint64_t i = 0; i < SIZE - 8; i++) {
        if (mem[i] != pattern(i)) {
            rat_printf("byte %lu differs from what the owner wrote\n", i);
            return 4;
        }
    }
    rat_printf("mapping without a grant: refused (%ld); after the grant: mapped at %p, "
               "the owner's %d KiB are all there\n", denied, mem, SIZE / 1024);

    uint64_t marker = MARKER;
    memcpy(mem + SIZE - 8, &marker, 8);   /* with a read-only grant: page fault */
    send((uint64_t)owner_pid, DONE, 0);
    return 0;                             /* no shm_unmap: exit cleans up */
}

int main(uint64_t role, uint64_t read_only)
{
    return role == 1 ? owner((int)read_only) : user();
}
