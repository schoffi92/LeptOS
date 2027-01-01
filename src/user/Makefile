# src/user/Makefile - builds the user programs as ELF files.
#
# Two kinds of programs, each directory one program:
#
#   programs/<name>/   native services and drivers: lib/ only, no C library
#   apps/<name>/       POSIX programs: newlib (the C library) plus the POSIX
#                      layer in posix/ that connects it to LeptOS
#
# Both end up as $(BUILD_DIR)/<name>.elf, found by directory: a new program
# needs no change here. The third-party libraries the POSIX apps use are
# in mk/<library>.mk; an app with settings of its own (extra libraries,
# flags) has them in apps/<name>/app.mk.

BUILD_DIR ?= ../../build/user
SYSROOT   ?= ../../build/sysroot

ifneq ($(shell command -v x86_64-elf-gcc 2>/dev/null),)
CROSS ?= x86_64-elf-
endif

CC   := $(CROSS)gcc
LD   := $(CROSS)ld
AR   := $(CROSS)ar
NASM ?= nasm

NASMFLAGS := -f elf64 -g -F dwarf
# --gc-sections: the linker starts at the entry point, follows every
# reference, and drops what nothing reaches. It works per section, so
# every function and variable gets its own (-ffunction-sections
# -fdata-sections, here and in newlib).
LDFLAGS   := -nostdlib -z max-page-size=0x1000 -T user.ld --gc-sections

# -MD, not -MMD: the C library's headers are system headers (-isystem), and a
# change in them (struct stat) must build everything again, too.
# User programs may use the FPU and SSE: the kernel saves those registers
# per task on every switch (the kernel itself is built without them).
COMMON_CFLAGS := -std=gnu11 -O2 -g -Wall -Wextra -fno-stack-protector \
                 -fno-pic -fno-pie -fno-asynchronous-unwind-tables -m64 \
                 -ffunction-sections -fdata-sections \
                 -I../include -MD -MP

# ---------------------------------------------------------------------------
# Native programs
# ---------------------------------------------------------------------------

CFLAGS := $(COMMON_CFLAGS) -ffreestanding -fno-builtin -Ilib

CRT0     := $(BUILD_DIR)/lib/crt0.asm.o
# The lib/ files for POSIX apps only, which native programs must not link:
# ttf.c (malloc + libm), httpc.c, tls.c and termline.c (newlib, sockets),
# audiodec.c and image.c (stdio, the decoders; built by mk/audiodec.mk and
# mk/image.mk), disks.c (posix_spawn: the disks command and window).
POSIX_ONLY_LIB := lib/rootrun.c lib/disks.c lib/ttf.c lib/httpc.c lib/tls.c lib/termline.c lib/audiodec.c lib/image.c lib/age.c lib/sshsig.c
LIB_OBJS := $(patsubst %.c,$(BUILD_DIR)/%.o,$(filter-out $(POSIX_ONLY_LIB),$(wildcard lib/*.c)))

PROGRAMS := $(notdir $(wildcard programs/*))
ELFS     := $(PROGRAMS:%=$(BUILD_DIR)/%.elf)

program_objs = $(patsubst %.c,$(BUILD_DIR)/%.o,$(wildcard programs/$(1)/*.c))

# A Qt Designer form a program compiles in: programs/<x>/<name>.ui becomes
# the C string <name>_ui in $(BUILD_DIR)/programs/<x>/<name>_ui.c, which
# <name>.c includes. The .ui stays the file to edit (in Designer).
# (.DEFAULT_GOAL: these rules come before "all" and must not become the goal.)
.DEFAULT_GOAL := all
UI_SRC := $(wildcard programs/*/*.ui apps/*/*.ui)
$(BUILD_DIR)/%_ui.c: %.ui ../../tools/ui2c.sh
	@mkdir -p $(dir $@)
	sh ../../tools/ui2c.sh $< $(notdir $*)_ui > $@
$(foreach u,$(UI_SRC),$(eval $(BUILD_DIR)/$(u:.ui=.o) $(BUILD_DIR)/app/$(u:.ui=.o): $(BUILD_DIR)/$(u:.ui=_ui.c)))

# ---------------------------------------------------------------------------
# POSIX apps
# ---------------------------------------------------------------------------

NEWLIB_INCLUDE := $(SYSROOT)/x86_64-elf/include
NEWLIB_LIB     := $(SYSROOT)/x86_64-elf/lib
GCC_INCLUDE    := $(shell $(CC) -print-file-name=include)
LIBGCC         := $(shell $(CC) -print-libgcc-file-name)

# -nostdinc: never the build machine's C library headers. Our posix/include
# comes first, so its sys/mman.h and sys/termios.h fill newlib's gaps.
# -U_FORTIFY_SOURCE: Ubuntu's gcc turns fortified string functions on by
# default; that is a setting of the build machine, not ours.
# The _POSIX_* macros announce optional POSIX features this system provides
# (newlib only sets them for the systems it knows): with them, time.h
# declares clock_gettime, CLOCK_MONOTONIC and nanosleep.
POSIX_FEATURES := -D_POSIX_TIMERS=200809L -D_POSIX_MONOTONIC_CLOCK=200809L

APP_CFLAGS := $(COMMON_CFLAGS) -nostdinc -U_FORTIFY_SOURCE $(POSIX_FEATURES) \
              -isystem posix/include -isystem $(NEWLIB_INCLUDE) -isystem $(GCC_INCLUDE) \
              -Ilib -Iposix

APP_CRT0  := $(BUILD_DIR)/app/posix/crt0.asm.o
# The POSIX layer, plus the parts of lib/ the apps use (built again with
# newlib's headers, in their own directory). In two lists, because a
# dynamically linked app finds them in two shared libraries
# (mk/sharedlibs.mk): LIBC_SRC in libc.so (with newlib), LIBGFX_SRC
# (windows, fonts, themes, forms, sound) in libgfx.so.
LIBC_SRC   := $(wildcard posix/*.c) lib/fs.c lib/pty_client.c lib/userdir.c lib/tls_get_addr.c lib/tz.c lib/rootrun.c lib/netconf.c lib/fwconf.c
LIBGFX_SRC := lib/gfx.c lib/gfxscale.c lib/ttf.c lib/appearance.c lib/inputcfg.c lib/padcfg.c lib/displaycfg.c lib/theme.c lib/xml.c \
              lib/uiform.c lib/audio.c lib/termline.c lib/textfield.c lib/clip.c lib/uitheme.c lib/uifont.c
# From newlib's libc/posix, which its build for us leaves out (no posix_dir
# for x86_64-elf): regular expressions (regcomp, regexec), fnmatch and
# glob, compiled unmodified into libc, for grep, sed and the shell.
NLPOSIX_DIR    := ../../third_party/newlib/newlib/libc/posix
NLPOSIX_NAMES  := regcomp regexec regerror regfree fnmatch glob collate collcmp
NLPOSIX_CFLAGS := -D_GNU_SOURCE -I$(NLPOSIX_DIR) -Wno-sign-compare -Wno-unused -Wno-implicit-fallthrough
NLPOSIX_OBJS   := $(NLPOSIX_NAMES:%=$(BUILD_DIR)/app/nlposix/%.o)
NLPOSIX_PIC    := $(NLPOSIX_NAMES:%=$(BUILD_DIR)/apppic/nlposix/%.o)
$(BUILD_DIR)/app/nlposix/%.o: $(NLPOSIX_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(NLPOSIX_CFLAGS) -c $< -o $@
$(BUILD_DIR)/apppic/nlposix/%.o: $(NLPOSIX_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(NLPOSIX_CFLAGS) -fPIC -DRAT_SHARED_LIB -c $< -o $@

POSIX_OBJS := $(patsubst %.c,$(BUILD_DIR)/app/%.o,$(LIBC_SRC) $(LIBGFX_SRC)) \
              $(BUILD_DIR)/app/posix/stack.asm.o \
              $(BUILD_DIR)/app/posix/sigjmp.asm.o $(NLPOSIX_OBJS)

# Third-party libraries for POSIX apps, each built once into a static
# library (.a). The linker takes from an archive only the object files an
# app actually needs: an app that does not use cJSON gets none of it.
THIRD_PARTY := ../../third_party

# The libraries, in this order: a library's settings may use those of the
# ones before it (curl and png use zlib's; netsurf uses netsurf-libs',
# png's, jpeg's, freetype's and webp's), and rules read their prerequisites when
# they are read.
LIB_MK := $(addprefix mk/,$(addsuffix .mk,cjson expat lua doom miniz mbedtls net libgit2 links \
                           zlib unz curl netsurf-libs png jpeg freetype lept2d webp netsurf ogg audiodec image office sheet mail pim print tcc ffi monocypher sdl2 intl mgf game daemon sound gl glu nasm dav1d ffmpeg fatfs))
include $(LIB_MK)

# What every POSIX app links and compiles with. (The order is kept as it
# was: the compiler records its flags in the debug info.)
APP_LIBS    := $(LIBGIT2_LIB) $(CJSON_LIB) $(LUA_LIB) $(DOOM_LIB) $(MINIZ_LIB) $(OSSL_LIB) $(NET_LIB) $(MBEDTLS_LIB) \
               $(INTL_LIB)
APP_CFLAGS  += -I$(LUA_DIR) -I$(DOOM_DIR) -I$(MINIZ_DIR) $(MBEDTLS_PUBLIC) -I$(LIBGIT2_DIR)/include -Ilib/ossl/include \
               -I$(CURL_DIR)/include
# cJSON parses nested arrays and objects recursively, about 64 bytes of
# stack per level. Its default limit, 1000 levels, would need ~64 KiB, and
# a user stack is 16 KiB: "[[[[..." from an untrusted file would crash an
# app before cJSON refused it. 128 levels stay under 9 KiB.
APP_CFLAGS  += -I$(THIRD_PARTY)/cJSON -DCJSON_NESTING_LIMIT=128
# stb_truetype (public domain), for lib/ttf.c.
APP_CFLAGS  += -I$(THIRD_PARTY)/stb
# dr_mp3 and dr_flac (public domain / MIT-0), for the play tool.
APP_CFLAGS  += -I$(THIRD_PARTY)/dr_libs
# TinySoundFont (MIT), for Doom's music.
APP_CFLAGS  += -I$(THIRD_PARTY)/tsf

APPS     := $(notdir $(wildcard apps/*))
APP_ELFS := $(APPS:%=$(BUILD_DIR)/%.elf)

app_objs = $(patsubst %.c,$(BUILD_DIR)/app/%.o,$(wildcard apps/$(1)/*.c))

# The apps with settings of their own: after the libraries, whose names
# they use.
include $(sort $(wildcard apps/*/app.mk))

# libc.so, libgfx.so and the apps linked against them (APP_DYNAMIC_<app>
# in an app.mk): after the app.mk files, which choose.
include ../../mk/libversions.mk
include mk/sharedlibs.mk

# ---------------------------------------------------------------------------
# Shared libraries (docs/shared_libraries.md)
# ---------------------------------------------------------------------------

# The dynamic loader, ld.so (ldso/): a native program at an address of its
# own, far from programs (0x400000), the heap (16 TiB) and mmap (32 TiB).
# It is a boot module: the kernel maps it beside every dynamically linked
# program, which names it as its interpreter (/lib/ld.so).
LDSO      := $(BUILD_DIR)/ldso.elf
LDSO_BASE := 0x7F0000000000
# Its objects are position-independent (pic/, below): ordinary code
# addresses its data with 32-bit absolute addresses, which cannot reach
# that high; PIC code addresses it relative to the instruction pointer.
LDSO_OBJS := $(patsubst %.c,$(BUILD_DIR)/pic/%.o,$(wildcard ldso/*.c) \
                 $(filter-out $(POSIX_ONLY_LIB) lib/minisig.c,$(wildcard lib/*.c))) \
             $(patsubst %.asm,$(BUILD_DIR)/%.asm.o,$(wildcard ldso/*.asm))
$(BUILD_DIR)/ldso.ld: user.ld
	@mkdir -p $(dir $@)
	sed 's/\. = 0x400000;/. = $(LDSO_BASE);/' $< > $@
	grep -q '$(LDSO_BASE)' $@
$(LDSO): $(CRT0) $(LDSO_OBJS) $(BUILD_DIR)/ldso.ld
	$(LD) -nostdlib -z max-page-size=0x1000 -T $(BUILD_DIR)/ldso.ld --gc-sections \
	    -o $@ $(CRT0) $(LDSO_OBJS)
	@echo "Built $@ (the dynamic loader)"

# A shared library's code is position-independent (PIC): it runs at
# whatever address the loader puts it. Its objects are built in a tree of
# their own. -z now: every symbol is bound at load time (the loader does
# no lazy binding); --hash-style=sysv: the symbol hash table the loader
# reads.
SO_LDFLAGS  := -shared --hash-style=sysv -z max-page-size=0x1000 -z now -z relro
# A dynamically linked program: ld's own linker script (it lays out the
# interpreter path, the dynamic table, GOT and PLT), from 0x400000 as
# user.ld, code on pages of its own.
DYN_LDFLAGS := -nostdlib -z max-page-size=0x1000 -z separate-code -z now -z relro \
               --hash-style=sysv -Ttext-segment=0x400000 -dynamic-linker /lib/ld.so

$(BUILD_DIR)/pic/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -fPIC -c $< -o $@

# The loader's tests (dyntest/): native libraries, and native programs
# linked against them. libdyn1 needs libdyn2; libdynmissing is never
# installed (dynmissing must not start).
DYN_TEST := $(BUILD_DIR)/libdyn0.so $(BUILD_DIR)/libdyn1.so $(BUILD_DIR)/libdyn2.so \
            $(BUILD_DIR)/libdyn3.so \
            $(BUILD_DIR)/libdynmissing.so \
            $(BUILD_DIR)/dynhello.elf $(BUILD_DIR)/dyntest.elf $(BUILD_DIR)/dynmissing.elf
$(BUILD_DIR)/libdyn0.so: $(BUILD_DIR)/pic/dyntest/dyn0.o
	$(LD) $(SO_LDFLAGS) -soname libdyn0.so -o $@ $^
$(BUILD_DIR)/libdyn2.so: $(BUILD_DIR)/pic/dyntest/dyn2.o
	$(LD) $(SO_LDFLAGS) -soname libdyn2.so -o $@ $^
$(BUILD_DIR)/libdyn1.so: $(BUILD_DIR)/pic/dyntest/dyn1.o $(BUILD_DIR)/libdyn2.so
	$(LD) $(SO_LDFLAGS) -soname libdyn1.so -o $@ $^
$(BUILD_DIR)/libdyn3.so: $(BUILD_DIR)/pic/dyntest/dyn3.o
	$(LD) $(SO_LDFLAGS) -soname libdyn3.so -o $@ $^
$(BUILD_DIR)/libdynmissing.so: $(BUILD_DIR)/pic/dyntest/dynmissinglib.o
	$(LD) $(SO_LDFLAGS) -soname libdynmissing.so -o $@ $^
$(BUILD_DIR)/dyntest.elf: $(CRT0) $(BUILD_DIR)/dyntest/dyntest.o $(LIB_OBJS) \
                          $(BUILD_DIR)/libdyn1.so $(BUILD_DIR)/libdyn2.so $(BUILD_DIR)/libdyn3.so
	$(LD) $(DYN_LDFLAGS) -o $@ $^
	@echo "Built $@ (dynamically linked)"
$(BUILD_DIR)/dynmissing.elf: $(CRT0) $(BUILD_DIR)/dyntest/dynmissing.o $(LIB_OBJS) \
                             $(BUILD_DIR)/libdynmissing.so
	$(LD) $(DYN_LDFLAGS) -o $@ $^
$(BUILD_DIR)/dynhello.elf: $(CRT0) $(BUILD_DIR)/dyntest/dynhello.o $(LIB_OBJS) $(BUILD_DIR)/libdyn0.so
	$(LD) $(DYN_LDFLAGS) -o $@ $^
	@echo "Built $@ (dynamically linked)"

# ---------------------------------------------------------------------------

.PHONY: all clean

all: $(ELFS) $(APP_ELFS) $(LDSO) $(DYN_TEST) $(SHARED_LIBS) $(LIBTCC1) $(TCC_RUNMAIN) $(TCC_CRT_EMPTY)

.SECONDEXPANSION:

# PROGRAM_LIBS_<program>: more objects for one native program (diskinit
# formats the ext2 data and boot partitions with the shared formatter, lays
# the disk out with lib/install, and makes the
# RatFS root with the RatFS library; the checkers and their tests use the
# RatFS and ext2 libraries' checkers too; whatever reads a partition table
# uses lib/parttable).
RATFS_LIB_OBJS := $(BUILD_DIR)/lib/ratfs/ratfs_rd.o $(BUILD_DIR)/lib/ratfs/ratfs_fmt.o
RATFSCK_OBJS   := $(RATFS_LIB_OBJS) $(BUILD_DIR)/lib/ratfs/ratfsck.o
INSTALL_LIB_OBJS := $(BUILD_DIR)/lib/install/install.o $(BUILD_DIR)/lib/parttable/parttable.o
PARTTABLE_OBJS := $(BUILD_DIR)/lib/parttable/parttable.o
PROGRAM_LIBS_diskinit := $(BUILD_DIR)/lib/ext2/ext2fmt.o $(RATFS_LIB_OBJS) $(INSTALL_LIB_OBJS)
PROGRAM_LIBS_leptinstall := $(PROGRAM_LIBS_diskinit) $(BUILD_DIR)/lib/fat32/fat32.o
PROGRAM_LIBS_mkfs.ratfs := $(RATFS_LIB_OBJS)
PROGRAM_LIBS_ratfsck := $(RATFSCK_OBJS) $(PARTTABLE_OBJS)
PROGRAM_LIBS_diskpart := $(PARTTABLE_OBJS)
PROGRAM_LIBS_usbstor := $(PARTTABLE_OBJS)
PROGRAM_LIBS_fs := $(PARTTABLE_OBJS)
PROGRAM_LIBS_gpttest := $(PARTTABLE_OBJS)
PROGRAM_LIBS_fscktest := $(RATFSCK_OBJS)
PROGRAM_LIBS_ext2fsck := $(BUILD_DIR)/lib/ext2/ext2fsck.o
PROGRAM_LIBS_ext2fscktest := $(BUILD_DIR)/lib/ext2/ext2fsck.o

$(ELFS): $(BUILD_DIR)/%.elf: $(CRT0) $$(call program_objs,$$*) $$(PROGRAM_LIBS_$$*) $(LIB_OBJS) user.ld
	$(LD) $(LDFLAGS) -o $@ $(filter %.o,$^)
	@echo "Built $@"

# The group lets the linker go back and forth: newlib calls our read/write,
# and our layer calls newlib's string functions and malloc. APP_FIRST_<app>:
# objects linked in whole, ahead of the app's own (constructors run in link
# order).
$(APP_STATIC_ELFS): $(BUILD_DIR)/%.elf: $(APP_CRT0) $$(APP_FIRST_$$*) $$(call app_objs,$$*) $(POSIX_OBJS) user.ld \
                                 $(NEWLIB_LIB)/libc.a $(APP_LIBS) $$(APP_LIBS_$$*)
	$(LD) $(LDFLAGS) -o $@ $(APP_CRT0) $(APP_FIRST_$*) $(call app_objs,$*) \
	    --start-group $(APP_LIBS_$*) $(APP_LIBS) $(POSIX_OBJS) $(NEWLIB_LIB)/libc.a $(NEWLIB_LIB)/libm.a \
	    $(LIBGCC) --end-group
	@echo "Built $@ (POSIX app)"

$(BUILD_DIR)/app/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -I$(BUILD_DIR)/$(dir $<) -c $< -o $@

$(BUILD_DIR)/app/%.asm.o: %.asm
	@mkdir -p $(dir $@)
	$(NASM) $(NASMFLAGS) $< -o $@

$(BUILD_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -I$(BUILD_DIR)/$(dir $<) -c $< -o $@

$(BUILD_DIR)/%.asm.o: %.asm
	@mkdir -p $(dir $@)
	$(NASM) $(NASMFLAGS) $< -o $@

clean:
	rm -rf $(BUILD_DIR)

-include $(shell find $(BUILD_DIR) -name '*.d' 2>/dev/null)
