# src/packs/lticker/pack.mk - builds lticker.lapp (included by the top Makefile).
#
# The example Lua daemon (type "lua-daemon", docs/daemons.md): ticker's
# twin, a script on the system's /bin/lua with require "daemon". It ships
# at the drive's root, uninstalled: `pkg install /lticker.lapp` gives it
# its /etc/daemons file and starts it (svctest does so).
LTICKER_LAPP := $(BUILD_DIR)/lticker.lapp
LOOSE_PACKS += $(LTICKER_LAPP)
$(LTICKER_LAPP): $(MKPACK) src/packs/lticker/manifest.json src/packs/lticker/lticker.lua
	@mkdir -p $(dir $@)
	$(MKPACK) $@ src/packs/lticker/manifest.json share/lticker/lticker.lua=src/packs/lticker/lticker.lua
