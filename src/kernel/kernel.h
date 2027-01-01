#pragma once

#include <stddef.h>
#include <stdint.h>

/* Core kernel services shared by all kernel files (implemented in main.c). */

void kprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
__attribute__((noreturn)) void panic(const char *msg);
/* The same, the backtrace starting at an exception's rip and rbp. */
__attribute__((noreturn)) void panic_at(const char *msg, uint64_t rip, uint64_t rbp);

/* Write exactly n characters to the kernel console (no format string). */
void console_write(const char *s, size_t n);

void *memset(void *dst, int c, size_t n);
void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
int memcmp(const void *a, const void *b, size_t n);
