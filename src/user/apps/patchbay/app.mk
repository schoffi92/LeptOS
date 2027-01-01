# src/user/apps/patchbay/app.mk - this app's own build settings (included by
# src/user/Makefile): MGF's and libsound's headers, and the remembered links,
# which the tray uses too.
$(BUILD_DIR)/app/apps/patchbay/%.o: APP_CFLAGS += $(MGF_CFLAGS) $(SOUND_CFLAGS)
APP_LIBS_patchbay := $(BUILD_DIR)/app/lib/audiopatch.o
