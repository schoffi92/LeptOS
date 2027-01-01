# src/user/apps/games/app.mk - this app's own build settings (included by
# src/user/Makefile): MGF's and libgame's headers.
# The post-processing settings' preview draws with libGL and libGLU.
$(BUILD_DIR)/app/apps/games/%.o: APP_CFLAGS += $(MGF_CFLAGS) $(GAME_CFLAGS) $(GL_CFLAGS)
