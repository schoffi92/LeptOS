# src/packs/doom/pack.mk - builds doom.lapp (included by the top Makefile).
#
# The reference pack: Doom as a .lapp (the Phase 4 dogfood target). Doom's
# game data is never in it: it is not free, the user adds it (doom.c).
DOOM_LAPP := $(BUILD_DIR)/doom.lapp
# Its achievements (libgame, docs/games.md; apps/doom/achieve.c watches the
# engine) and their badges, drawn once by tools/badges.py doom.
DOOM_BADGES := $(wildcard src/packs/doom/badges/*.png)
PACKS += $(DOOM_LAPP)
$(DOOM_LAPP): $(MKPACK) $(BUILD_DIR)/user/doom.elf src/packs/doom/manifest.json $(call pack_locale_mo,doom) \
              src/drive/home/jack/Desktop/Doom.desktop third_party/timgm6mb/TimGM6mb.sf2 \
              src/packs/doom/achievements.json $(DOOM_BADGES) \
              third_party/doom/LICENSE $(LICENSE_DIR)/tinysoundfont.txt
	@mkdir -p $(dir $@)
	$(MKPACK) $@ src/packs/doom/manifest.json \
	    bin/doom=$(BUILD_DIR)/user/doom.elf \
	    $(call pack_locale,doom) \
	    share/doom/COPYING=third_party/doom/LICENSE \
	    share/doom/TinySoundFont.txt=$(LICENSE_DIR)/tinysoundfont.txt \
	    share/doom/TimGM6mb.sf2=third_party/timgm6mb/TimGM6mb.sf2 \
	    share/doom/TimGM6mb.copyright=third_party/timgm6mb/copyright \
	    share/doom/achievements.json=src/packs/doom/achievements.json \
	    $(foreach f,$(DOOM_BADGES),share/doom/badges/$(notdir $(f))=$(f)) \
	    share/applications/Doom.desktop=src/drive/home/jack/Desktop/Doom.desktop
