# src/packs/devkit/pack.mk - builds devkit.lapp (included by the top Makefile).
#
# DevKit: the window over /bin/devkit, which fetches, builds and installs
# the DevKit repository's ports and examples (docs/devkit-ports.md). The
# pack takes the stripped program, its manifest and its translations
# (src/packs/devkit/locale, domain "devkit"; mk/locale.mk).
DEVKIT_LAPP := $(BUILD_DIR)/devkit.lapp
PACKS += $(DEVKIT_LAPP)
$(DEVKIT_LAPP): $(MKPACK) src/packs/devkit/manifest.json $(DP)/devkitwin \
		$(call pack_locale_mo,devkit)
	$(MKPACK) $@ src/packs/devkit/manifest.json bin/devkitwin=$(DP)/devkitwin \
	    $(call pack_locale,devkit)
