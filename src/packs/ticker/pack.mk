# src/packs/ticker/pack.mk - builds ticker.lapp (included by the top Makefile).
#
# The example daemon (docs/daemons.md): a native-daemon pack on libdaemon.
# It ships at the drive's root, uninstalled: `pkg install /ticker.lapp`
# gives it its /etc/daemons file and starts it (svctest does so).
TICKER_LAPP := $(BUILD_DIR)/ticker.lapp
LOOSE_PACKS += $(TICKER_LAPP)
$(TICKER_LAPP): $(MKPACK) src/packs/ticker/manifest.json $(DP)/ticker
	@mkdir -p $(dir $@)
	$(MKPACK) $@ src/packs/ticker/manifest.json bin/ticker=$(DP)/ticker
