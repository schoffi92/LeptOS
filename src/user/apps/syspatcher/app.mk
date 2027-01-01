# src/user/apps/syspatcher/app.mk - this app's own build settings (included
# by src/user/Makefile): MGF's header.
$(BUILD_DIR)/app/apps/syspatcher/%.o: APP_CFLAGS += $(MGF_CFLAGS)
