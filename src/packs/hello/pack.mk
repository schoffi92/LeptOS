# src/packs/hello/pack.mk - builds hello.lapp (included by the top Makefile).
#
# A tiny pack that ships at the drive's root, uninstalled, so the boot
# checks can exercise `pkg install` with it.
HELLO_LAPP := $(BUILD_DIR)/hello.lapp
LOOSE_PACKS += $(HELLO_LAPP)
$(HELLO_LAPP): $(MKPACK) $(BUILD_DIR)/user/hello.elf src/packs/hello/manifest.json
	@mkdir -p $(dir $@)
	$(MKPACK) $@ src/packs/hello/manifest.json bin/hello=$(BUILD_DIR)/user/hello.elf
