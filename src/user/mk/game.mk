# src/user/mk/game.mk (included by src/user/Makefile).
#
# libgame (lib/game: achievements, stats, saves, time played; lgame.h):
# -fPIC, into libgame.a, which mk/sharedlibs.mk makes /lib/libgame.so of,
# on libcjson.so (the pack's JSON), libgfx.so (the unlock's notification)
# and libintl.so (its words).
GAME_LIB    := $(BUILD_DIR)/app/lib/libgame.a
GAME_SRC    := $(wildcard lib/game/*.c)
GAME_OBJ    := $(patsubst lib/game/%.c,$(BUILD_DIR)/app/lib/game/%.o,$(GAME_SRC))
GAME_CFLAGS := -Ilib/game

$(BUILD_DIR)/app/lib/game/%.o: lib/game/%.c lib/game/lgame.h lib/gfx.h Makefile mk/game.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -fPIC -c $< -o $@
$(GAME_LIB): $(GAME_OBJ)
	$(AR) rcs $@.new $^
	mv $@.new $@
