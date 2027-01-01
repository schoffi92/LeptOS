# src/packs/calc/pack.mk - builds calc.lapp (included by the top Makefile).
#
# A Lua app (type "lua-app"): the pack holds only the script and its data,
# and runs on the system's /bin/lua. The manifest's "lua" block names the
# Lua version and modules it needs; /bin/lua checks them at launch.
#
# The calculator: needs the gfx and sys modules. Its translations are in
# src/packs/calc/locale (domain "calc"; mk/locale.mk).
CALC_LAPP := $(BUILD_DIR)/calc.lapp
PACKS += $(CALC_LAPP)
$(CALC_LAPP): $(MKPACK) src/packs/calc/manifest.json src/packs/calc/calc.lua \
             $(call pack_locale_mo,calc)
	@mkdir -p $(dir $@)
	$(MKPACK) $@ src/packs/calc/manifest.json \
	    share/calc/calc.lua=src/packs/calc/calc.lua \
	    $(call pack_locale,calc)
