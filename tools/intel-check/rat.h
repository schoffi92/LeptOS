/* intel-check: what intel.c uses from LeptOS's rat.h, on the build
   machine. print collects the log for the checks to read; the geometry
   call is recorded. */
#pragma once

#include <stdio.h>
#include <stddef.h>
#include <stdint.h>

void print(const char *s);
#define rat_snprintf snprintf
long intel_host_geometry(uint32_t width, uint32_t height, uint32_t pitch);
#define sys_display_geometry intel_host_geometry

/* DMA memory: a buffer of the check's own, at a made-up physical address. */
#include <rat/abi.h>
long intel_host_dma_alloc(uint64_t size, struct rat_dma *result);
#define sys_dma_alloc intel_host_dma_alloc
