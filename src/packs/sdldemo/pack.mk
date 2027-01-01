# src/packs/sdldemo/pack.mk - builds sdldemo.lapp (included by the top Makefile).
#
# The SDL 2 demo: a POSIX program on libSDL2.so (docs/sdl2.md), with its
# desktop launcher.
SDLDEMO_LAPP := $(BUILD_DIR)/sdldemo.lapp
PACKS += $(SDLDEMO_LAPP)
$(SDLDEMO_LAPP): $(MKPACK) src/packs/sdldemo/manifest.json $(DP)/sdldemo src/share/Desktop/SDLDemo.desktop
	$(MKPACK) $@ src/packs/sdldemo/manifest.json bin/sdldemo=$(DP)/sdldemo \
	    share/applications/SDLDemo.desktop=src/share/Desktop/SDLDemo.desktop
