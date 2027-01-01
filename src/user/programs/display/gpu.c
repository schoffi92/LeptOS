/*
 * Choosing the backend (gpu.h): ask each in turn, most capable first; the
 * framebuffer backend is last and takes any machine with a framebuffer.
 */

#include "gpu.h"
#include "rat.h"

const struct gpu_backend *gpu;

static const struct gpu_backend *const backends[] = {
    &gpu_svga,
    &gpu_intel,
    &gpu_fb,
};

int gpu_init(uint64_t arg0, uint64_t arg1)
{
    const struct display_boot *b = (const struct display_boot *)arg0;
    if (!b || arg1 != DISPLAY_BOOT_VERSION || b->version != DISPLAY_BOOT_VERSION)
        return -1;

    char line[96];
    if (b->pci_vendor)
        rat_snprintf(line, sizeof line, "graphics card %04x:%04x\n", b->pci_vendor, b->pci_device);
    else
        rat_snprintf(line, sizeof line, "no graphics card: the boot framebuffer only\n");
    print(line);

    for (unsigned i = 0; i < sizeof backends / sizeof backends[0]; i++) {
        const struct gpu_backend *g = backends[i];
        if (!g->probe(b))
            continue;
        if (g->init(b) != 0) {
            rat_snprintf(line, sizeof line, "backend %s could not start\n", g->name);
            print(line);
            continue;
        }
        gpu = g;
        rat_snprintf(line, sizeof line, "backend %s, %ux%u\n", g->name, g->width(), g->height());
        print(line);
        return 0;
    }
    return -1;
}
