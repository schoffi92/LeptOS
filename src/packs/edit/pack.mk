# src/packs/edit/pack.mk - builds edit.lapp (included by the top Makefile).
#
# A Lua app (type "lua-app"): the pack holds only the script and its data,
# and runs on the system's /bin/lua. The manifest's "lua" block names the
# Lua version and modules it needs; /bin/lua checks them at launch.
#
# The text editor: a terminal Lua app ("terminal": true -- applaunch opens it
# in a Terminal window; /bin/edit runs it in the shell's own terminal).
# Its translations are in src/packs/edit/locale (domain "edit").
EDIT_LAPP := $(BUILD_DIR)/edit.lapp
PACKS += $(EDIT_LAPP)
$(EDIT_LAPP): $(MKPACK) src/packs/edit/manifest.json src/packs/edit/edit.lua \
             $(call pack_locale_mo,edit)
	@mkdir -p $(dir $@)
	$(MKPACK) $@ src/packs/edit/manifest.json \
	    share/edit/edit.lua=src/packs/edit/edit.lua \
	    $(call pack_locale,edit)
