/*
 * stack.c - what the One True AWK (third_party/awk, all of the program)
 * needs of LeptOS: a deeper stack than the 16 KiB every process gets. Its
 * parser, its expressions and awk functions that call themselves recurse in C.
 */

#include <stddef.h>

#include "posix.h"

const size_t posix_stack_size = 1024 * 1024;
