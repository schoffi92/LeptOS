# src/user/apps/mgftest/app.mk - this app's own build settings (included
# by src/user/Makefile): MGF's header.
$(BUILD_DIR)/app/apps/mgftest/%.o: APP_CFLAGS += $(MGF_CFLAGS)
