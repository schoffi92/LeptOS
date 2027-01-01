# src/packs/clock/pack.mk - builds clock.lapp (included by the top Makefile).
#
# An app as a pack: a native program that used to sit in /bin. The pack
# takes the stripped program (as /bin had it, from $(DP)), its manifest
# and its translations (src/packs/clock/locale, domain "clock"; mk/locale.mk).
CLOCK_LAPP := $(BUILD_DIR)/clock.lapp
PACKS += $(CLOCK_LAPP)
$(CLOCK_LAPP): $(MKPACK) src/packs/clock/manifest.json $(DP)/clock \
		$(call pack_locale_mo,clock)
	$(MKPACK) $@ src/packs/clock/manifest.json bin/clock=$(DP)/clock \
	    $(call pack_locale,clock)
