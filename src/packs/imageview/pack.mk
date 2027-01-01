# src/packs/imageview/pack.mk - builds imageview.lapp (included by the top Makefile).
#
# The Image Viewer: a Lua app (type "lua-app") on the system's /bin/lua,
# needing gfx 1.6 (the mouse wheel, img:scale/rotate/flip) and sys 1.3
# (sys.dir, for the folder's other pictures). Its translations are in
# src/packs/imageview/locale (domain "imageview").
#
# A structured Lua pack: main.lua at the top, its modules in src/, which
# /bin/lua --pack puts on package.path (docs/manifest.md, "Lua apps").
IMAGEVIEW_LAPP := $(BUILD_DIR)/imageview.lapp
PACKS += $(IMAGEVIEW_LAPP)
# Its unit tests, tests/*.lua, go in the pack too: lua --test /apps/imageview.
IMAGEVIEW_SRC := $(wildcard src/packs/imageview/src/*.lua)
IMAGEVIEW_TESTS := $(wildcard src/packs/imageview/tests/*.lua)
$(IMAGEVIEW_LAPP): $(MKPACK) src/packs/imageview/manifest.json src/packs/imageview/main.lua $(IMAGEVIEW_SRC) \
                   $(IMAGEVIEW_TESTS) \
                   $(call pack_locale_mo,imageview)
	@mkdir -p $(dir $@)
	$(MKPACK) $@ src/packs/imageview/manifest.json \
	    main.lua=src/packs/imageview/main.lua \
	    $(foreach f,$(IMAGEVIEW_SRC),src/$(notdir $(f))=$(f)) \
	    $(foreach f,$(IMAGEVIEW_TESTS),tests/$(notdir $(f))=$(f)) \
	    $(call pack_locale,imageview)
