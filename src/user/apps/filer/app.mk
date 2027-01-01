# src/user/apps/filer/app.mk - this app's own build settings (included
# by src/user/Makefile): MGF's header.
$(BUILD_DIR)/app/apps/filer/%.o: APP_CFLAGS += $(MGF_CFLAGS)
# A picture pasted as a file: libimage.so writes the PNG.
APP_LIBS_filer := $(IMAGE_LIBS)
