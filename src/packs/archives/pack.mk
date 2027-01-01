# src/packs/archives/pack.mk - builds archives.lapp (included by the top Makefile).
#
# Archives: a Lua app (type "lua-app") on the system's /bin/lua that looks
# into and unpacks zip, tar and gzip files and packs folders. The work is
# done by unzip, zip, tar and gzip through io.popen (libc 2.4's popen).
# gfx 1.6 (the mouse wheel), sys 1.3 (sys.dir). Its translations are in
# src/packs/archives/locale (domain "archives").
ARCHIVES_LAPP := $(BUILD_DIR)/archives.lapp
PACKS += $(ARCHIVES_LAPP)
$(ARCHIVES_LAPP): $(MKPACK) src/packs/archives/manifest.json src/packs/archives/archives.lua \
                  $(call pack_locale_mo,archives)
	@mkdir -p $(dir $@)
	$(MKPACK) $@ src/packs/archives/manifest.json \
	    share/archives/archives.lua=src/packs/archives/archives.lua \
	    $(call pack_locale,archives)
