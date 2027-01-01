# src/packs/monitor/pack.mk - builds monitor.lapp (included by the top Makefile).
#
# An app as a pack: a native program that used to sit in /bin. The pack
# takes the stripped program (as /bin had it, from $(DP)), its manifest
# and its translations (src/packs/monitor/locale, domain "monitor"; mk/locale.mk).
MONITOR_LAPP := $(BUILD_DIR)/monitor.lapp
PACKS += $(MONITOR_LAPP)
$(MONITOR_LAPP): $(MKPACK) src/packs/monitor/manifest.json $(DP)/monitor \
		$(call pack_locale_mo,monitor)
	$(MKPACK) $@ src/packs/monitor/manifest.json bin/monitor=$(DP)/monitor \
	    $(call pack_locale,monitor)
