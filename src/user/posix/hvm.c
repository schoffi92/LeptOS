/*
 * hvm.c: <hvm.h>, virtual machines, over SYS_HVM and virtd.
 */

#include <errno.h>
#include <hvm.h>
#include <string.h>

#include "posix.h"
#include "rat.h"

#ifdef RAT_SIM
#define CALL(op, a, b) ((void)(a), (void)(b), (int64_t)RAT_ENXIO)
#define ASK(max)       ((void)(max), (int64_t)RAT_ENXIO)
#else
#define CALL(op, a, b) sys_hvm((op), (uint64_t)(a), (uint64_t)(b))
#define ASK(max)       sys_hvm_ask(max)
#endif

static int result(int64_t r)
{
    return r < 0 ? posix_fail(r) : (int)r;
}

int hvm_info(struct rat_hvm_info *info)
{
    memset(info, 0, sizeof *info);
    info->state = RAT_HVM_NO_CPU;
    int64_t r = CALL(RAT_HVM_INFO, info, sizeof *info);
    return r == RAT_ENXIO ? 0 : result(r);
}

int hvm_create(uint64_t *max)
{
    struct rat_hvm_info info;
    if (hvm_info(&info) != 0)
        return -1;
    if (info.state != RAT_HVM_READY) {
        errno = ENXIO;
        return -1;
    }
    int64_t r = ASK(max);
    if (r >= 0 && max)
        *max &= ~(uint64_t)4095;        /* a size hvm_memory takes: whole pages */
    return result(r < 0 ? r : CALL(RAT_HVM_CREATE, 0, 0));
}

int hvm_destroy(void)
{
    return result(CALL(RAT_HVM_DESTROY, 0, 0));
}

void *hvm_memory(uint64_t guest, size_t size, int readonly)
{
    struct rat_hvm_memory m = { .guest = guest, .size = size,
                                .flags = readonly ? RAT_HVM_MEM_READONLY : 0 };
    int64_t r = CALL(RAT_HVM_MEMORY, &m, 0);
    if (r < 0) {
        posix_fail(r);
        if (r == RAT_ENOSPC)
            errno = ENOMEM;
        return NULL;
    }
    return (void *)m.address;
}

int hvm_cpu_add(void)
{
    return result(CALL(RAT_HVM_CPU_ADD, 0, 0));
}

int hvm_get_state(int cpu, struct rat_hvm_state *state)
{
    return result(CALL(RAT_HVM_GET_STATE, cpu, state));
}

int hvm_set_state(int cpu, const struct rat_hvm_state *state)
{
    return result(CALL(RAT_HVM_SET_STATE, cpu, state));
}

int hvm_run(int cpu, struct rat_hvm_run *run)
{
    return result(CALL(RAT_HVM_RUN, cpu, run));
}

int hvm_kick(int cpu)
{
    return result(CALL(RAT_HVM_KICK, cpu, 0));
}

void hvm_long_mode(struct rat_hvm_state *s, uint64_t cr3)
{
    s->cs = (struct rat_hvm_segment){ 0x10, 0xA9B, 0xFFFFFFFF, 0 };
    s->ss = s->ds = s->es = s->fs = s->gs = (struct rat_hvm_segment){ 0x18, 0xC93, 0xFFFFFFFF, 0 };
    s->cr3 = cr3;
    s->cr4 = 1 << 5;                    /* PAE */
    s->cr0 = 0x80000011;                /* PG, ET, PE */
    s->efer = 1 << 8 | 1 << 10;         /* LME, LMA */
    s->cpl = 0;
}

/* Bits of CPUID's answers a guest does not get. */
#define LEAF1_ECX_NO  (1u << 3 | 1u << 5 | 1u << 6 | 1u << 7 | 1u << 8 | 1u << 12 | 1u << 15 | 1u << 17 | \
                       1u << 21 | 1u << 24 | 1u << 26 | 1u << 27 | 1u << 28 | 1u << 29)
                      /* monitor vmx smx eist tm2 fma pdcm pcid x2apic deadline xsave osxsave avx f16c */
#define LEAF1_EDX_NO  (1u << 7 | 1u << 9 | 1u << 12 | 1u << 14 | 1u << 21 | 1u << 22 | 1u << 28 | 1u << 29)
                      /* mce apic mtrr mca ds acpi htt tm */
#define LEAF7_EBX_YES (1u << 0 | 1u << 3 | 1u << 7 | 1u << 8 | 1u << 9 | 1u << 18 | 1u << 19 | 1u << 20 | \
                       1u << 23 | 1u << 29)
                      /* fsgsbase bmi1 smep bmi2 erms rdseed adx smap clflushopt sha */
#define EXT1_ECX_YES  (1u << 0 | 1u << 4 | 1u << 5 | 1u << 6 | 1u << 7 | 1u << 8)
                      /* lahf cr8 lzcnt sse4a misalignsse prefetchw */
#define EXT1_EDX_NO   (1u << 7 | 1u << 9 | 1u << 12 | 1u << 14 | 1u << 27)
                      /* mce apic mtrr mca rdtscp */

void hvm_cpuid(struct rat_hvm_run *run, int cpu, int cpu_count)
{
    uint32_t leaf = (uint32_t)run->regs[RAT_HVM_RAX], sub = (uint32_t)run->regs[RAT_HVM_RCX];
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(leaf), "c"(sub));
    switch (leaf) {
    case 0:
        if (a > 7)
            a = 7;
        break;
    case 1:
        b = (b & 0xFFFF) | (uint32_t)cpu_count << 16 | (uint32_t)cpu << 24;
        c = (c & ~LEAF1_ECX_NO) | 1u << 31;         /* "in a virtual machine" */
        d &= ~LEAF1_EDX_NO;
        if (cpu_count > 1)
            d |= 1u << 28;
        break;
    case 2:
    case 4:
        break;                                      /* the caches */
    case 7:
        b = sub ? 0 : b & LEAF7_EBX_YES;
        a = c = d = 0;
        break;
    case 0x40000000:
        a = leaf;
        memcpy(&b, "Lept", 4);
        memcpy(&c, "OS G", 4);
        memcpy(&d, "uest", 4);
        break;
    case 0x80000000:
        if (a > 0x80000008)
            a = 0x80000008;
        break;
    case 0x80000001:
        c &= EXT1_ECX_YES;
        d &= ~EXT1_EDX_NO;
        break;
    case 0x80000002: case 0x80000003: case 0x80000004:
    case 0x80000005: case 0x80000006:
        break;                                      /* its name; the caches */
    case 0x80000007:
        a = b = c = 0;
        d &= 1u << 8;                               /* a steady TSC */
        break;
    case 0x80000008:
        a = (a & 0xFF00) | 40;                      /* RAT_HVM_GUEST_END */
        b = c = d = 0;
        break;
    default:
        a = b = c = d = 0;
    }
    run->regs[RAT_HVM_RAX] = a;
    run->regs[RAT_HVM_RBX] = b;
    run->regs[RAT_HVM_RCX] = c;
    run->regs[RAT_HVM_RDX] = d;
    run->rip = run->next_rip;
}

void hvm_exception(struct rat_hvm_run *run, int vector, int has_code, uint32_t code)
{
    run->event = RAT_HVM_EVENT(vector, RAT_HVM_EVENT_EXCEPTION, has_code, code);
}
