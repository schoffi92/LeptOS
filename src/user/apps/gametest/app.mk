# src/user/apps/gametest/app.mk - this app's own build settings (included
# by src/user/Makefile): libgame's header.
$(BUILD_DIR)/app/apps/gametest/%.o: APP_CFLAGS += $(GAME_CFLAGS)
