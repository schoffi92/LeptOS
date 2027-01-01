# src/user/apps/sdltest/app.mk - this app's own build settings (included
# by src/user/Makefile, after the libraries).
#
# The SDL 2 test: libSDL2.so, with SDL's headers as mk/sdl2.mk stages them,
# and libsound's, for a node to record from.
APP_LIBS_sdltest := $(SDL_LIB)
$(BUILD_DIR)/app/apps/sdltest/%.o: APP_CFLAGS += $(SDL_CFLAGS) $(SOUND_CFLAGS)
$(BUILD_DIR)/app/apps/sdltest/sdltest.o: $(SDL_STAMP)
