# src/packs/epubreader/pack.mk - builds epubreader.lapp (included by the top Makefile).
#
# A Lua app (type "lua-app"): the pack holds only the script and its data,
# and runs on the system's /bin/lua. The manifest's "lua" block names the
# Lua version and modules it needs; /bin/lua checks them at launch.
#
# The EPUB reader: the reader script, a sample book (needs gfx, zip, sys) and
# the hyphenation patterns (third_party/hyph-utf8, unmodified). Its
# translations are in src/packs/epubreader/locale (domain "epubreader").
EPUB_LAPP := $(BUILD_DIR)/epubreader.lapp
EPUB_HYPH := $(addprefix third_party/hyph-utf8/,hyph-en-us.pat.txt hyph-en-us.hyp.txt \
                                                hyph-hu.pat.txt hyph-de-1996.pat.txt)
PACKS += $(EPUB_LAPP)
$(EPUB_LAPP): $(MKPACK) src/packs/epubreader/manifest.json src/packs/epubreader/epubreader.lua \
              src/packs/epubreader/settings.ui src/packs/epubreader/sample.epub \
              $(EPUB_HYPH) $(LICENSE_DIR)/hyphenation.txt $(call pack_locale_mo,epubreader)
	@mkdir -p $(dir $@)
	$(MKPACK) $@ src/packs/epubreader/manifest.json \
	    share/epubreader/epubreader.lua=src/packs/epubreader/epubreader.lua \
	    share/epubreader/settings.ui=src/packs/epubreader/settings.ui \
	    share/epubreader/sample.epub=src/packs/epubreader/sample.epub \
	    $(foreach f,$(EPUB_HYPH),share/epubreader/hyph/$(notdir $(f))=$(f)) \
	    share/epubreader/hyph/LICENSES.txt=$(LICENSE_DIR)/hyphenation.txt \
	    $(call pack_locale,epubreader)
