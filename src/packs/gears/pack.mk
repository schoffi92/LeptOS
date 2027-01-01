# src/packs/gears/pack.mk - builds gears.lapp (included by the top Makefile).
#
# The OpenGL demo: a POSIX program on libSDL2.so and libGL.so
# (docs/opengl.md), with its desktop launcher.
GEARS_LAPP := $(BUILD_DIR)/gears.lapp
PACKS += $(GEARS_LAPP)
$(GEARS_LAPP): $(MKPACK) src/packs/gears/manifest.json $(DP)/gears src/share/Desktop/Gears.desktop
	$(MKPACK) $@ src/packs/gears/manifest.json bin/gears=$(DP)/gears \
	    share/applications/Gears.desktop=src/share/Desktop/Gears.desktop
