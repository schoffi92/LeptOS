# src/packs/greet/pack.mk - builds greet.lapp (included by the top Makefile).
#
# A pre-installed pack used to test the runner (applaunch).
GREET_LAPP := $(BUILD_DIR)/greet.lapp
PACKS += $(GREET_LAPP)
$(GREET_LAPP): $(MKPACK) $(BUILD_DIR)/user/greet.elf src/packs/greet/manifest.json
	@mkdir -p $(dir $@)
	$(MKPACK) $@ src/packs/greet/manifest.json bin/greet=$(BUILD_DIR)/user/greet.elf
