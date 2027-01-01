/*
 * simdl.h: Lua C modules in the simulator (simdl.c loads them, src/sim/cc
 * builds them). A module built by simcc has a table, leptos_sim_imports,
 * of what it takes from the simulator's Lua: Lua's functions, and the C
 * library's that are LeptOS's there (lx_fopen...). simdl.c fills it in, so
 * the program that loads it exports nothing, on Linux and Windows alike.
 */
#ifndef SIMDL_H
#define SIMDL_H

#include <stdint.h>

#define SIMDL_VERSION 1                 /* simcc writes it too */

struct simdl_import {
    const char *name;                   /* NULL: the end */
    void **slot;                        /* the module's jump goes through it */
    intptr_t data;                      /* 1: a variable; its value is copied */
};

struct simdl_table {
    intptr_t version;
    struct simdl_import imports[];
};

/* What a module may take (made from cc/exports.txt; mk/sim.mk). */
struct simdl_export {
    const char *name;                   /* NULL: the end */
    void *address;
};
extern const struct simdl_export simdl_exports[];

#endif
