# src/user/apps/devkitwin/app.mk - this app's own build settings (included
# by src/user/Makefile): MGF's header.
$(BUILD_DIR)/app/apps/devkitwin/%.o: APP_CFLAGS += $(MGF_CFLAGS)
