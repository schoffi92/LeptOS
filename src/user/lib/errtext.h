#pragma once
#include <stdint.h>

/* What a RAT_E* code (rat/abi.h) means, in words, for messages of native
   programs: "no such file or directory". POSIX programs use strerror. */
const char *rat_strerror(int64_t error);
