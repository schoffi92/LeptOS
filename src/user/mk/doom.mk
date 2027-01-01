# src/user/mk/doom.mk (included by src/user/Makefile).
#
# Doom: the doomgeneric engine (unmodified upstream) as a static library; the
# LeptOS backend that drives it is the app apps/doom. -fno-strict-aliasing:
# the engine puns pointers, which -O2 would otherwise be free to miscompile.
DOOM_DIR    := $(THIRD_PARTY)/doom
DOOM_LIB    := $(BUILD_DIR)/app/lib/libdoom.a
DOOM_OBJS   := $(patsubst $(DOOM_DIR)/%.c,$(BUILD_DIR)/app/lib/doom/%.o,$(wildcard $(DOOM_DIR)/*.c))
DOOM_CFLAGS := -fno-strict-aliasing -Wno-unused -Wno-sign-compare
# Sound on: the engine then drives DG_sound_module (apps/doom/sound.c). Its
# i_sound.c includes <SDL_mixer.h> for nothing; apps/doom/compat has an empty one.
DOOM_CFLAGS += -DFEATURE_SOUND -Iapps/doom/compat

$(BUILD_DIR)/app/lib/doom/%.o: $(DOOM_DIR)/%.c Makefile mk/doom.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(DOOM_CFLAGS) -c $< -o $@

$(DOOM_LIB): $(DOOM_OBJS)
	$(AR) rcs $@ $^
