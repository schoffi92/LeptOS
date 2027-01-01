# src/packs/jukebox/pack.mk - builds jukebox.lapp (included by the top Makefile).
#
# The music player: a Lua app (type "lua-app") on the system's /bin/lua,
# needing audio 1.3 (sound files, levels, internet radio, the equalizer), gfx 1.5 (gfx.wait over its two
# windows, the user's theme) and sys 1.3 (sys.dir, for Add folder). Its
# translations are in src/packs/jukebox/locale (domain "jukebox").
JUKEBOX_LAPP := $(BUILD_DIR)/jukebox.lapp
PACKS += $(JUKEBOX_LAPP)
$(JUKEBOX_LAPP): $(MKPACK) src/packs/jukebox/manifest.json src/packs/jukebox/jukebox.lua \
                 src/packs/jukebox/eqwin.lua \
                 src/packs/jukebox/stations.m3u \
                 $(call pack_locale_mo,jukebox)
	@mkdir -p $(dir $@)
	$(MKPACK) $@ src/packs/jukebox/manifest.json \
	    share/jukebox/jukebox.lua=src/packs/jukebox/jukebox.lua \
	    share/jukebox/eqwin.lua=src/packs/jukebox/eqwin.lua \
	    share/jukebox/stations.m3u=src/packs/jukebox/stations.m3u \
	    $(call pack_locale,jukebox)
