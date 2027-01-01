# src/user/apps/notifyd/app.mk - this app's own build settings (included
# by src/user/Makefile): MGF's header.
$(BUILD_DIR)/app/apps/notifyd/%.o: APP_CFLAGS += $(MGF_CFLAGS)
