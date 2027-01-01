# RatKernel top-level Makefile.
#
#   make          build the kernel and the user programs
#   make iso      build the bootable GRUB ISO (build/ratkernel.iso)
#   make run      boot the ISO in QEMU (serial output on this terminal)
#   make packs    build the .lapp packs only
#   make devkit   the developer kit in devkit/ (mk/devkit.mk; make devkit-check tries it)
#   make intel-check  the Intel display backend against fake registers (mk/tools.mk)
#   make tcp-check    netd's TCP against a peer and a clock of its own (mk/tools.mk)
#   make pim-check    calendars and a server that misbehaves (mk/tools.mk)
#   make mail-check   Mail's threads and servers that misbehave (mk/tools.mk)
#   make hid-check    the HID report descriptor parser (pads) against known descriptors (mk/tools.mk)
#   make xbox-check   the Xbox controller driver against known packets (mk/tools.mk)
#   make intl-check   message translation (lib/intl.c) against glibc's and Python's gettext
#   make pot      translation templates from the sources, merged into the .po files (mk/locale.mk)
#   make clean    remove the build tree, except the newlib build (sysroot)
#   make distclean  remove all of the build tree
#
# The build is split by what it makes:
#
#   src/kernel/Makefile      the kernel (a sub-make)
#   src/user/Makefile        the user programs and their libraries (a sub-make;
#                            src/user/mk/*.mk, one per library)
#   mk/tools.mk              the build tools, run on this machine
#   mk/assets.mk             fonts, forms, sounds, icons, themes
#   src/packs/*/pack.mk      one per pack (.lapp)
#   mk/drive.mk              the drive image and the partitioned disk
#   mk/iso.mk                the ISO, run, clean

# Where the build happens. In WSL or a virtual machine, with the repo on a
# Windows drive (/mnt/...), every file access crosses into Windows: a stat
# costs 0.3 to 2.5 ms there and ~1 us on the machine's own disk, and make
# stats thousands of files even when nothing changed. So the build tree goes
# to that disk, one per checkout, and only the finished ISO is copied back to
# build/ here, where Windows (VirtualBox, pack_release.bat) finds it.
# Elsewhere it is build/. Override with make BUILD_DIR=<dir>.
ifneq ($(filter /mnt/%,$(CURDIR)),)
BUILD_DIR  ?= $(HOME)/.cache/ratkernel$(patsubst /mnt%,%,$(CURDIR))
else
BUILD_DIR  ?= build
endif
OUT_DIR    := build
KERNEL     := $(BUILD_DIR)/kernel/kernel.elf
HOSTCC     ?= gcc
SYSROOT    := $(BUILD_DIR)/sysroot
NEWLIB     := $(SYSROOT)/x86_64-elf/lib/libc.a
QEMU       ?= qemu-system-x86_64
# The programs as the drive and the packs carry them: stripped (mk/drive.mk).
DP         := $(BUILD_DIR)/drive-programs
# The packs, filled in by src/packs/*/pack.mk: installed ones, and loose ones
# that ship uninstalled at the drive's root.
PACKS       :=
LOOSE_PACKS :=

.PHONY: all kernel user newlib iso run run-efi clean distclean

# The third-party sources are not in the repository: third_party/fetch.py gets
# them, and notes which list (files.sha256) it did that for.
ifneq ($(filter-out clean distclean,$(or $(MAKECMDGOALS),all)),)
ifneq ($(shell cmp -s third_party/files.sha256 third_party/.fetched && echo there),there)
$(error The third-party sources are missing or out of date. Get them with: python3 third_party/fetch.py)
endif
endif

all: kernel user

kernel:
	$(MAKE) -C src/kernel BUILD_DIR=$(abspath $(BUILD_DIR))/kernel

# User programs: build/user/<name>.elf, loaded by GRUB as modules. The
# POSIX apps among them need newlib.
user: newlib
	$(MAKE) -C src/user BUILD_DIR=$(abspath $(BUILD_DIR))/user SYSROOT=$(abspath $(SYSROOT))

# What the two sub-makes produce. They decide themselves what to recompile;
# these empty rules tie their output files to them. Make runs the sub-make
# first, then looks at the file's time again: a program the sub-make did not
# touch keeps its old time, so nothing built from it is redone. (Depending
# on the phony `user` directly would redo everything on every build: a phony
# target always counts as just made.)
$(BUILD_DIR)/user/%.elf: user ;
$(BUILD_DIR)/user/%.so: user ;
$(KERNEL): kernel ;
# Reached only through these pattern rules, the programs would count as
# "intermediate" files, which make deletes when it finishes -- and then
# relinks them all next time. They are the sub-make's results: keep them.
.PRECIOUS: $(BUILD_DIR)/user/%.elf $(BUILD_DIR)/user/%.so

# newlib, the C library for user programs (third_party/newlib), built once
# into build/sysroot. After replacing third_party/newlib: make distclean.
# What was compiled with the headers of the one before goes: its struct stat
# may be another one, and FFmpeg's own make does not know. (Not the programs
# for this computer, *host*: another job may be making them just now.)
newlib: $(NEWLIB)

$(NEWLIB): tools/build-newlib.sh
	sh tools/build-newlib.sh $(SYSROOT)
	[ ! -d $(BUILD_DIR)/user ] || find $(BUILD_DIR)/user -mindepth 1 -maxdepth 1 ! -name '*host*' -exec rm -rf {} +

# In this order: a rule's prerequisites are read when make reads the rule,
# so what a part names must be defined by the parts before it (the packs use
# the tools, the drive takes the assets and the packs, the ISO the drive).
include mk/tools.mk
include mk/assets.mk
include mk/locale.mk
include mk/media.mk
include mk/licenses.mk
include $(sort $(wildcard src/packs/*/pack.mk))
include mk/disk.mk
include mk/drive.mk
include mk/iso.mk
include mk/patch.mk
include mk/site.mk
include mk/devkit.mk
include mk/sim.mk
