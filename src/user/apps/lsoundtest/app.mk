# src/user/apps/lsoundtest/app.mk - this app's own build settings (included
# by src/user/Makefile): libsound's header.
$(BUILD_DIR)/app/apps/lsoundtest/%.o: APP_CFLAGS += $(SOUND_CFLAGS)
