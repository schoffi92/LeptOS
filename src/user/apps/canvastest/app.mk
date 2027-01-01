# src/user/apps/canvastest/app.mk - this app's own build settings (included
# by src/user/Makefile): it compiles the patch window's picture in.
$(BUILD_DIR)/app/apps/canvastest/%.o: APP_CFLAGS += $(MGF_CFLAGS) -Iapps/patchbay
