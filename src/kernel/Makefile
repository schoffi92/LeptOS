# src/kernel/Makefile - builds the lept kernel ELF image.
#
# Uses an x86_64-elf cross compiler when one is installed, otherwise the
# host gcc/ld (fine on x86-64 Linux / WSL with the flags below).

BUILD_DIR ?= ../../build/kernel
KERNEL    := $(BUILD_DIR)/kernel.elf

ifneq ($(shell command -v x86_64-elf-gcc 2>/dev/null),)
CROSS ?= x86_64-elf-
endif

CC   := $(CROSS)gcc
LD   := $(CROSS)ld
NASM ?= nasm

CFLAGS := -std=gnu11 -O2 -g -Wall -Wextra \
          -ffreestanding -fno-builtin -fno-stack-protector \
          -fno-pic -fno-pie -fno-asynchronous-unwind-tables \
          -fno-omit-frame-pointer \
          -m64 -mno-red-zone -mgeneral-regs-only -mcmodel=kernel \
          -I../include \
          -MMD -MP
NASMFLAGS := -f elf64 -g -F dwarf

# KERNEL_LOAD=high asks GRUB to load the kernel as high as it can instead of
# at its link address (asm/start.asm), to test that it runs anywhere. The
# choice is remembered in a stamp file, so changing it rebuilds start.asm.
KERNEL_LOAD ?= low
ifeq ($(KERNEL_LOAD),high)
NASMFLAGS += -DRELOC_PREFERENCE=2
endif
LOAD_STAMP := $(BUILD_DIR)/load-$(KERNEL_LOAD).stamp
LDFLAGS   := -nostdlib -n -z max-page-size=0x1000 -T linker.ld

C_SRCS   := $(shell find . -type f -name '*.c' -printf '%P\n')
ASM_SRCS := $(shell find . -type f -name '*.asm' -printf '%P\n')
OBJS     := $(addprefix $(BUILD_DIR)/,$(ASM_SRCS:.asm=.asm.o) $(C_SRCS:.c=.o))

.PHONY: all clean

all: $(KERNEL)

$(KERNEL): $(OBJS) linker.ld
	$(LD) $(LDFLAGS) -o $@ $(OBJS)
	@echo "Built $@"

# Makefile too: changed flags (the frame pointers the panic's backtrace
# follows, crash.c) rebuild everything.
$(BUILD_DIR)/%.o: %.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/%.asm.o: %.asm
	@mkdir -p $(dir $@)
	$(NASM) $(NASMFLAGS) $< -o $@

$(BUILD_DIR)/asm/start.asm.o: $(LOAD_STAMP)
$(LOAD_STAMP):
	@mkdir -p $(dir $@)
	@rm -f $(BUILD_DIR)/load-*.stamp
	@touch $@

clean:
	rm -rf $(BUILD_DIR)

-include $(OBJS:.o=.d)
