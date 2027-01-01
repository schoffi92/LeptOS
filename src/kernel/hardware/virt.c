/*
 * virt.c: which processor virtualization there is, and switching it on for
 * each processor (virt.h).
 */

#include "virt.h"
#include "cpu.h"
#include "smp.h"
#include "../kernel.h"
#include "../memory/vmm.h"

#include <rat/abi.h>
#include <rat/hvm.h>

#define CPUID1_ECX_VMX      (1u << 5)
#define CPUID_EXT1_ECX_SVM  (1u << 2)

const struct virt_ops *virt;
static const struct virt_ops *found;    /* the processor has it; `virt` once it is on */
static struct rat_hvm_info info = { .state = RAT_HVM_NO_CPU };

uint32_t virt_features(void) { return info.features; }
uint32_t virt_asids(void) { return info.asids; }

static const struct virt_ops *find(void)
{
    uint32_t a, b, c, d;
    cpuid(1, &a, &b, &c, &d);
    if (c & CPUID1_ECX_VMX)
        return &vmx_ops;
    cpuid(0x80000000, &a, &b, &c, &d);
    if (a < 0x80000001)
        return NULL;
    cpuid(0x80000001, &a, &b, &c, &d);
    return c & CPUID_EXT1_ECX_SVM ? &svm_ops : NULL;
}

void virt_init(int allowed)
{
    found = find();
    if (found) {
        info.vendor = found == &vmx_ops ? RAT_HVM_VENDOR_INTEL : RAT_HVM_VENDOR_AMD;
        info.state = found->look(&info);
        if (info.state == RAT_HVM_READY && !allowed)
            info.state = RAT_HVM_TURNED_OFF;
        if (info.state == RAT_HVM_READY)
            info.state = found->setup() ? found->enable() : RAT_HVM_NO_MEMORY;
    }

    static const char *const why[] = {
        [RAT_HVM_NO_CPU] = "the processor has neither AMD SVM nor Intel VT-x",
        [RAT_HVM_FIRMWARE] = "is turned off in the firmware's setup",
        [RAT_HVM_NO_NESTED] = "is too old here: no nested paging",
        [RAT_HVM_TURNED_OFF] = "is turned off (nosvm, novmx)",
        [RAT_HVM_NO_MEMORY] = "found no memory",
    };
    if (info.state == RAT_HVM_READY) {
        info.cpus = 1;
        virt = found;
        kprintf("Virtual machines: %s revision %u with nested paging, %u ASIDs\n",
                found->name, info.revision, info.asids);
    } else {
        kprintf("Virtual machines: not available: %s%s%s\n", found ? found->name : "",
                found ? " " : "", why[info.state] ? why[info.state] : "");
    }
}

void virt_init_cpu(void)
{
    if (!virt)
        return;
    struct rat_hvm_info mine = { 0 };
    uint32_t state = find() == found ? found->look(&mine) : RAT_HVM_NO_CPU;
    if (state == RAT_HVM_READY)
        state = found->enable();
    if (state == RAT_HVM_READY) {
        info.cpus++;
        /* A guest may move between processors: only what all of them have. */
        info.features &= mine.features;
        if (mine.asids < info.asids)
            info.asids = mine.asids;
        return;
    }
    virt = NULL;
    info.state = RAT_HVM_SOME_CPUS;
    kprintf("Virtual machines: not available: CPU %d could not switch %s on\n",
            this_cpu()->index, found->name);
}

int64_t virt_info(uint64_t buffer, uint64_t size)
{
    if (size > sizeof info)
        size = sizeof info;
    if (!size)
        return RAT_EINVAL;
    if (!vmm_user_range_ok(buffer, size, 1))
        return RAT_EFAULT;
    memcpy((void *)buffer, &info, size);
    return 0;
}
