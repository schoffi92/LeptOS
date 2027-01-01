# src/packs/paint/pack.mk - builds paint.lapp (included by the top Makefile).
#
# An app as a pack: a native program that used to sit in /bin. The pack
# takes the stripped program (as /bin had it, from $(DP)), its manifest
# and its translations (src/packs/paint/locale, domain "paint"; mk/locale.mk).
PAINT_LAPP := $(BUILD_DIR)/paint.lapp
PACKS += $(PAINT_LAPP)
$(PAINT_LAPP): $(MKPACK) src/packs/paint/manifest.json $(DP)/winpaint \
		$(call pack_locale_mo,paint)
	$(MKPACK) $@ src/packs/paint/manifest.json bin/winpaint=$(DP)/winpaint \
	    $(call pack_locale,paint)
