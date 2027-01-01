# src/user/apps/sdldemo/app.mk - this app's own build settings (included
# by src/user/Makefile, after the libraries).
#
# The SDL 2 demo (sdldemo.lapp): libSDL2.so, with SDL's headers as
# mk/sdl2.mk stages them.
APP_LIBS_sdldemo := $(SDL_LIB)
$(BUILD_DIR)/app/apps/sdldemo/%.o: APP_CFLAGS += $(SDL_CFLAGS)
$(BUILD_DIR)/app/apps/sdldemo/sdldemo.o: $(SDL_STAMP)
