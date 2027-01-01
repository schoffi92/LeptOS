#include "boot_modules.h"
#include "kernel.h"
#include "memory/vmm.h"

#define MAX_BOOT_MODULES 96      /* the ISO: about 40 programs and the pre-installed packs */

static struct boot_module modules[MAX_BOOT_MODULES];
static int module_count;

static int str_equal(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

void boot_module_add(const char *name, uint64_t phys_start, uint64_t phys_end)
{
    if (module_count == MAX_BOOT_MODULES) {
        kprintf("  warning: too many boot modules, ignoring '%s'\n", name);
        return;
    }
    struct boot_module *m = &modules[module_count++];
    uint64_t i = 0;
    for (; name[i] && i < sizeof(m->name) - 1; i++)
        m->name[i] = name[i];
    m->name[i] = '\0';
    m->phys_start = phys_start;
    m->phys_end = phys_end;
}

const struct boot_module *boot_module_find(const char *name)
{
    for (int i = 0; i < module_count; i++)
        if (str_equal(modules[i].name, name))
            return &modules[i];
    return NULL;
}

const uint8_t *boot_module_data(const struct boot_module *m)
{
    return phys_to_virt(m->phys_start);
}

uint64_t boot_module_size(const struct boot_module *m)
{
    return m->phys_end - m->phys_start;
}

const struct boot_module *boot_module_at(uint64_t i)
{
    return i < (uint64_t)module_count ? &modules[i] : NULL;
}
