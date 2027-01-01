# src/user/apps/doom/app.mk - this app's own build settings (included by
# src/user/Makefile): achieve.c uses libgame (lib/game/lgame.h).
$(BUILD_DIR)/app/apps/doom/%.o: APP_CFLAGS += $(GAME_CFLAGS)
