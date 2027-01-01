# mk/disk.mk - booting from a disk: GRUB's BIOS images for the installer,
# and `make disk`, a whole bootable disk image made on this machine.
#
# GRUB on a disk is two pieces (lib/install writes them): boot.img's code
# in the MBR and core.img in the sectors before partition 1. core.img is
# made here with the modules an installed disk needs and an early config
# (src/boot/grub-early.cfg) that finds the boot partition by its label.
# Both go on the drive, in /usr/lib/grub/i386-pc/, for leptinstall.
#
# grub-early.cfg has no comments, and must not have any: core.img runs it
# with GRUB's rescue parser, which knows no "#" (a comment line is a command
# that fails) and takes an apostrophe in one as the start of a quoted string
# that swallows the lines after it. What it does: find the partition
# labelled LEPTBOOT, make it the root and the prefix's device, and read the
# grub.cfg there (the installer's). --hint: the disk the BIOS booted is
# hd0, and its boot partition is partition 3 -- with LeptOS on two disks,
# each must start its own system, not the first LEPTBOOT found.

#
# On a GPT disk (layout version 3) core.img lives in the BIOS boot
# partition instead (the hint is then hd0,gpt3), and UEFI firmware starts
# GRUB's x86_64-efi image, BOOTX64.EFI, from the EFI System Partition. That
# one needs no early config: its prefix "(,gpt3)/boot/grub" names partition
# 3 of the disk it was started from, so two LeptOS disks each boot their
# own system. It is unsigned: Secure Boot must be off.

GRUB_PC_DIR   := /usr/lib/grub/i386-pc
GRUB_EFI_DIR  := /usr/lib/grub/x86_64-efi
GRUB_BOOT_IMG := $(BUILD_DIR)/grub/boot.img
GRUB_CORE_IMG := $(BUILD_DIR)/grub/core.img
GRUB_EFI_IMG  := $(BUILD_DIR)/grub/BOOTX64.EFI
GRUB_CORE_MODULES := biosdisk part_msdos part_gpt ext2 search search_label configfile normal \
                     multiboot2 all_video echo test
GRUB_EFI_MODULES  := part_gpt part_msdos ext2 configfile normal multiboot2 all_video efi_gop \
                     echo test

$(GRUB_EFI_IMG): mk/disk.mk
	@mkdir -p $(dir $@)
	@test -d $(GRUB_EFI_DIR) || { echo "ERROR: $(GRUB_EFI_DIR) missing."; \
		echo "Install it: sudo apt install grub-efi-amd64-bin"; exit 1; }
	grub-mkimage -O x86_64-efi -o $@ -p "(,gpt3)/boot/grub" $(GRUB_EFI_MODULES)

$(GRUB_BOOT_IMG):
	@mkdir -p $(dir $@)
	@test -f $(GRUB_PC_DIR)/boot.img || { echo "ERROR: $(GRUB_PC_DIR)/boot.img missing."; \
		echo "Install it: sudo apt install grub-pc-bin"; exit 1; }
	cp $(GRUB_PC_DIR)/boot.img $@

# core.img has sectors 1-2047 (partition 1 starts at 2048): 1023.5 KiB.
# A temporary name, so a core.img that is too big never stays behind.
$(GRUB_CORE_IMG): src/boot/grub-early.cfg mk/disk.mk
	@mkdir -p $(dir $@)
	grub-mkimage -O i386-pc -o $@.new -c src/boot/grub-early.cfg -p /boot/grub $(GRUB_CORE_MODULES)
	@size=$$(stat -c %s $@.new); if [ $$size -gt $$((2047 * 512)) ]; then \
		echo "ERROR: core.img is $$size bytes; it must fit in 2047 sectors."; exit 1; fi
	mv $@.new $@

DRIVE_GRUB_ARGS := usr/lib/grub/i386-pc/boot.img:0644=$(GRUB_BOOT_IMG) \
                   usr/lib/grub/i386-pc/core.img:0644=$(GRUB_CORE_IMG) \
                   usr/lib/grub/x86_64-efi/BOOTX64.EFI:0644=$(GRUB_EFI_IMG)

# mkbootdisk: the disk image tool (lib/install, the RatFS and ext2 code).
MKBOOTDISK := $(BUILD_DIR)/tools/mkbootdisk
$(MKBOOTDISK): tools/mkbootdisk/mkbootdisk.c src/user/lib/install/install.c \
               src/user/lib/install/install.h src/user/lib/ext2/ext2fmt.c src/user/lib/ext2/ext2fmt.h \
               $(PARTTABLE_SRC) src/user/lib/fat32/fat32.c src/user/lib/fat32/fat32.h \
               $(RATFS_LIB_DEPS)
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Isrc/include -Isrc/user/lib -Isrc/user/lib/ratfs \
	    -Isrc/user/lib/ext2 -Isrc/user/lib/install -Isrc/user/lib/fat32 -o $@ \
	    tools/mkbootdisk/mkbootdisk.c src/user/lib/install/install.c src/user/lib/ext2/ext2fmt.c \
	    src/user/lib/parttable/parttable.c src/user/lib/fat32/fat32.c $(RATFS_LIB_SRC)
