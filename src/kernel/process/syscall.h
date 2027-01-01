#pragma once

#include "../hardware/isr.h"

/* System call numbers, arguments and error codes: see <rat/abi.h>. */

/* Called by isr_handler for int 0x80. */
void syscall_dispatch(struct interrupt_frame *frame);
