# src/packs/software/pack.mk - builds software.lapp (included by the top Makefile).
#
# The Software Center and its command scpt. They are the DevKit's
# (examples/software in its repository) and are changed there: src/ is an
# unmodified copy, brought up to date with
#   make software-update DEVKIT_REPO=path/to/LeptOS-DevKit
# The copy is built as a developer builds it, with the devkit made here
# (mk/devkit.mk, read after this file) and signed with PACK_KEY.
SOFTWARE_LAPP  := $(BUILD_DIR)/software.lapp
SOFTWARE_SRC   := $(shell find src/packs/software/src -type f)
SOFTWARE_BUILD := $(abspath $(BUILD_DIR))/software
PACKS += $(SOFTWARE_LAPP)
$(SOFTWARE_LAPP): $(SOFTWARE_SRC) $(abspath $(BUILD_DIR))/devkit/.devkit src/packs/software/pack.mk
	rm -rf $(SOFTWARE_BUILD)
	mkdir -p $(SOFTWARE_BUILD)
	cp -r src/packs/software/src/. $(SOFTWARE_BUILD)/
	$(DEVKIT_RUN) make -s -C $(SOFTWARE_BUILD) DEVKIT=$(DEVKIT_BUILD) lapp
	cp $(SOFTWARE_BUILD)/software.lapp $@

.PHONY: software-update
software-update:
	@test -f "$(DEVKIT_REPO)/examples/software/scpt.c" || { echo "make software-update DEVKIT_REPO=path/to/LeptOS-DevKit"; exit 1; }
	rm -rf src/packs/software/src
	mkdir -p src/packs/software/src
	git -C "$(DEVKIT_REPO)" -c core.autocrlf=false archive HEAD:examples/software | tar xf - -C src/packs/software/src
