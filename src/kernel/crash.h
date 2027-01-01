#pragma once

#include <stdint.h>

/*
 * The panic screen and the crash record.
 *
 * A panic shows what happened in a form a person can read and photograph:
 * the message, where (a backtrace, by function name, from the kernel's own
 * symbols), when, and the kernel messages just before it. It also writes
 * all that into a crash record in RAM that a warm reset (the reset button,
 * panic=<s>) usually leaves alone: the next boot finds it, and crashsave
 * keeps it in /var/log (docs/install.md, "Trying a real PC").
 */

/* After pmm_init: take the record's pages before anyone else can. */
void crash_claim(void);

/* After vmm_init: look for a record from the last boot; read panic=<s>. */
void crash_init(const char *cmdline);

/* The panic screen; then halt, or restart after panic=<s>. rbp (and rip,
   or 0) start the backtrace: an exception's frame, or the caller's. */
__attribute__((noreturn)) void crash_panic(const char *msg, uint64_t rip, uint64_t rbp);

/* The record from the last boot, for SYS_CRASH: its length (0: none),
   copying up to len bytes to out. */
uint64_t crash_saved(char *out, uint64_t len);

/* It is kept on disk now: no longer offered (in RAM either). */
void crash_forget(void);

/* A test: read an address nothing maps (a page fault in the kernel, so the
   exception's way to the panic screen). */
void crash_test_fault(void);

/* Where the record goes this boot (0: nowhere), for hwreport. */
void crash_places(uint64_t out[2]);
