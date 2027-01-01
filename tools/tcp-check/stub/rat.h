/* stub/rat.h - for tcp-check: what netd/tcp.c takes from the native rat.h. */
#ifndef STUB_RAT_H
#define STUB_RAT_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <rat/abi.h>
#define rat_printf(...) ((void)0)
int64_t sys_reply(uint64_t client, const void *reply, size_t len);
static inline int64_t sys_watch(uint64_t pid) { (void)pid; return 0; }
#endif
