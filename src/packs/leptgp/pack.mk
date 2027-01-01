# src/packs/leptgp/pack.mk - builds leptgp.lapp (included by the top Makefile).
#
# A Lua app (type "lua-app"): the pack holds only the script and its data,
# and runs on the system's /bin/lua. The manifest's "lua" block names the
# Lua version and modules it needs; /bin/lua checks them at launch.
#
# LeptOS GP, the racing game: the script, its HUD font and the menu music
# (needs gfx 1.3, audio, sys).
#
# The music is the game's own: tools/mkmusic has the notes and plays them
# into raw 22 kHz mono samples at build time, which the game streams
# without a decoder. To use other music, give a 16-bit WAV instead:
#   make LEPTGP_MUSIC_WAV=path/to/music.wav
# and mkpcm converts it.
LEPTGP_LAPP := $(BUILD_DIR)/leptgp.lapp
LEPTGP_MUSIC_WAV ?=
LEPTGP_MUSIC := $(BUILD_DIR)/leptgp/music.raw
# Its achievements (libgame, docs/games.md) and their badges, drawn once by
# tools/badges.py leptgp.
LEPTGP_BADGES := $(wildcard src/packs/leptgp/badges/*.png)
PACKS += $(LEPTGP_LAPP)

ifeq ($(LEPTGP_MUSIC_WAV),)
$(LEPTGP_MUSIC): $(MKMUSIC)
	@mkdir -p $(dir $@)
	$(MKMUSIC) $@ 22050
else
$(LEPTGP_MUSIC): $(MKPCM) $(LEPTGP_MUSIC_WAV)
	@mkdir -p $(dir $@)
	$(MKPCM) $(LEPTGP_MUSIC_WAV) $@ 22050
endif

$(LEPTGP_LAPP): $(MKPACK) src/packs/leptgp/manifest.json src/packs/leptgp/leptgp.lua \
                third_party/fonts/racingsansone/RacingSansOne-Regular.ttf src/packs/leptgp/OFL.txt \
                src/packs/leptgp/achievements.json $(LEPTGP_BADGES) \
                $(LEPTGP_MUSIC) $(call pack_locale_mo,leptgp)
	@mkdir -p $(dir $@)
	$(MKPACK) $@ src/packs/leptgp/manifest.json \
	    share/leptgp/leptgp.lua=src/packs/leptgp/leptgp.lua \
	    share/leptgp/RacingSansOne-Regular.ttf=third_party/fonts/racingsansone/RacingSansOne-Regular.ttf \
	    share/leptgp/OFL.txt=src/packs/leptgp/OFL.txt \
	    share/leptgp/music.raw=$(LEPTGP_MUSIC) \
	    share/leptgp/achievements.json=src/packs/leptgp/achievements.json \
	    $(foreach f,$(LEPTGP_BADGES),share/leptgp/badges/$(notdir $(f))=$(f)) \
	    $(call pack_locale,leptgp)
