# mk/iso.mk - the bootable ISO, booting it, and cleaning up.

ISO_DIR := $(BUILD_DIR)/iso
ISO     := $(BUILD_DIR)/ratkernel.iso
ISO_OUT := $(OUT_DIR)/ratkernel.iso

# The ISO is a real file: grub-mkrescue runs only when the kernel, a
# program, a drive image, a pack or grub.cfg is newer than it.
iso: $(ISO_OUT)

# The pre-installed packs are boot modules, not files on the drive: the
# registry names each as /proc/boot/<name>.lapp, and GRUB loads it from the
# ISO's /boot/packs. ISO_GRUB_CFG is src/boot/grub.cfg with a module line
# for each in place of its @PACK_MODULES@ line. Only the ISO (and the disk
# image made from it) loads them: the drive stays small, and an install
# can leave packs out.
ISO_PACK_NAMES := $(shell sed -n 's|^\([a-z0-9]*\) .* /proc/boot/\1\.lapp$$|\1|p' src/drive/var/lib/pkg/registry)
ISO_PACKS      := $(ISO_PACK_NAMES:%=$(BUILD_DIR)/%.lapp)
ifneq ($(filter-out $(PACKS),$(ISO_PACKS)),)
$(error the registry names packs no pack.mk builds: $(filter-out $(PACKS),$(ISO_PACKS)))
endif
ISO_GRUB_CFG   := $(BUILD_DIR)/grub.cfg

# make iso TESTS=1: the first menu entry runs the boot tests (tests.list).
ISO_TESTS := $(BUILD_DIR)/iso-tests-$(if $(TESTS),on,off)
$(ISO_TESTS):
	@mkdir -p $(dir $@)
	@rm -f $(BUILD_DIR)/iso-tests-*
	@touch $@
$(ISO_GRUB_CFG): src/boot/grub.cfg src/drive/var/lib/pkg/registry mk/iso.mk $(ISO_TESTS)
	@mkdir -p $(dir $@)
	awk -v packs="$(ISO_PACK_NAMES)" '/@PACK_MODULES@/ { n = split(packs, a, " "); \
	    for (i = 1; i <= n; i++) printf "    module2 /boot/packs/%s.lapp %s.lapp\n", a[i], a[i]; skip = 1; next } \
	    skip && /^ *#/ { next } { skip = 0; print }' src/boot/grub.cfg > $@
	@[ -z "$(TESTS)" ] || sed -i '0,/^    load_ratkernel$$/s//    load_ratkernel tests/' $@
	@grep -q 'packs/' $@ || { echo "ERROR: no pack modules in $@"; rm -f $@; exit 1; }

ifneq ($(ISO_OUT),$(ISO))
# With the ISO's own time: build/ may be a shared folder whose times are another
# computer's. If that one's clock is ahead, the copy would look newer than the
# next ISO, and an old one would stay there.
$(ISO_OUT): $(ISO)
	@mkdir -p $(OUT_DIR)
	cp $(ISO) $@
	touch -r $(ISO) $@
	@echo "Copied to $@"
endif

$(ISO): $(KERNEL) $(wildcard $(BUILD_DIR)/user/*.elf) $(DRIVE) $(PARTS) $(ISO_PACKS) $(ISO_GRUB_CFG) | kernel user
	@mkdir -p $(ISO_DIR)/boot/grub
	cp $(KERNEL) $(ISO_DIR)/boot/kernel.elf
	cp $(BUILD_DIR)/user/*.elf $(ISO_DIR)/boot/
	cp $(DRIVE) $(ISO_DIR)/boot/drive.img
	cp $(PARTS) $(ISO_DIR)/boot/parts.img
	rm -rf $(ISO_DIR)/boot/packs
	mkdir -p $(ISO_DIR)/boot/packs
	cp $(ISO_PACKS) $(ISO_DIR)/boot/packs/
	cp $(ISO_GRUB_CFG) $(ISO_DIR)/boot/grub/grub.cfg
	@test -d /usr/lib/grub/i386-pc -a -d /usr/lib/grub/x86_64-efi || \
		{ echo "ERROR: GRUB files missing (/usr/lib/grub/i386-pc for BIOS, x86_64-efi for UEFI)."; \
		echo "Install them: sudo apt install grub-pc-bin grub-efi-amd64-bin mtools xorriso"; exit 1; }
	grub-mkrescue -o $(ISO) $(ISO_DIR) -- -volid LEPTOS 2>&1
	@xorriso -indev stdio:$(ISO) -report_el_torito plain 2>/dev/null | grep -q "El Torito boot img.*BIOS" || \
		{ echo "ERROR: $(ISO) has no BIOS El Torito boot record (not bootable)."; rm -f $(ISO); exit 1; }
	@xorriso -indev stdio:$(ISO) -report_el_torito plain 2>/dev/null | grep -q "El Torito boot img.*UEFI" || \
		{ echo "ERROR: $(ISO) has no UEFI boot image (is mtools installed?)."; rm -f $(ISO); exit 1; }
	@echo "Built $(ISO)"

run: iso
	$(QEMU) -cdrom $(ISO) -m 256M -serial stdio -no-reboot -no-shutdown

# The same with UEFI firmware (OVMF, from the ovmf package). GRUB passes the
# ACPI tables in the boot information, and the screen is a GOP framebuffer.
OVMF ?= /usr/share/ovmf/OVMF.fd
run-efi: iso
	@test -f $(OVMF) || { echo "ERROR: no UEFI firmware at $(OVMF): sudo apt install ovmf"; exit 1; }
	$(QEMU) -bios $(OVMF) -cdrom $(ISO) -m 512M -serial stdio -no-reboot -no-shutdown

# make disk: build/leptos-disk.img, DISK_MB big, a disk that boots LeptOS
# with no ISO: what leptinstall makes, from the ISO's files (mk/disk.mk has
# the tools). The boot partition (ext2, LEPTBOOT) gets the kernel and the
# modules the ISO's grub.cfg loads, and a grub.cfg that loads them with
# root=<the disk's signature, random>. It is a GPT disk (layout version 3)
# that boots with UEFI or a BIOS; DISK_LAYOUT=mbr makes the version 2 MBR
# disk of before, which boots with a BIOS only.
#   VirtualBox: VBoxManage convertfromraw build/leptos-disk.img leptos.vdi
DISK_MB   ?= 4096
DISK_IMG  := $(BUILD_DIR)/leptos-disk.img
DISK_OUT  := $(OUT_DIR)/leptos-disk.img
DISK_BOOT := $(BUILD_DIR)/disk-boot.img

disk: $(DISK_OUT)

ifneq ($(DISK_OUT),$(DISK_IMG))
$(DISK_OUT): $(DISK_IMG)
	@mkdir -p $(OUT_DIR)
	cp --sparse=always $(DISK_IMG) $@
	@echo "Copied to $@"
endif

$(DISK_IMG): $(ISO) $(MKBOOTDISK) $(MKEXT2) $(EXT2FSCK) $(GRUB_BOOT_IMG) $(GRUB_CORE_IMG) \
             $(GRUB_EFI_IMG)
	@set -e; sig=$$(od -An -N4 -tx4 /dev/urandom | tr -d ' '); \
	[ "$$sig" != 00000000 ] || sig=1eb70500; \
	$(MKBOOTDISK) cfg $$sig $(ISO_GRUB_CFG) > $(BUILD_DIR)/disk-grub.cfg; \
	$(MKEXT2) -L LEPTBOOT $(DISK_BOOT) 256M boot/ boot/grub/ \
	    boot/grub/grub.cfg=$(BUILD_DIR)/disk-grub.cfg \
	    $$($(MKBOOTDISK) items $(ISO_GRUB_CFG) $(ISO_DIR)/boot); \
	$(EXT2FSCK) -fn $(DISK_BOOT); \
	$(MKBOOTDISK) $(if $(filter mbr,$(DISK_LAYOUT)),disk-mbr,disk) $@ $(DISK_MB) $$sig \
	    $(DRIVE) $(DISK_BOOT) $(GRUB_BOOT_IMG) $(GRUB_CORE_IMG) $(GRUB_EFI_IMG)
	@echo "Built $@"

.PHONY: disk

# Keeps the newlib build: it takes minutes and only changes with newlib.
clean:
	@mkdir -p $(BUILD_DIR)
	find $(BUILD_DIR) -mindepth 1 -maxdepth 1 ! -name sysroot -exec rm -rf {} +
	rm -f $(ISO_OUT)

distclean:
	rm -rf $(BUILD_DIR)
	rm -f $(ISO_OUT)
