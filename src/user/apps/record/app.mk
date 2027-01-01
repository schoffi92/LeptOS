# src/user/apps/record/app.mk - this app's own build settings (included by
# src/user/Makefile): libsound's header.
$(BUILD_DIR)/app/apps/record/%.o: APP_CFLAGS += $(SOUND_CFLAGS)
