# src/user/apps/imgtest/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries).
#
# The image decoder test: libpng and libjpeg on zlib.
APP_LIBS_imgtest := $(PNG_LIB) $(JPEG_LIB) $(ZLIB_LIB)
$(BUILD_DIR)/app/apps/imgtest/%.o: APP_CFLAGS += $(PNG_CFLAGS) $(JPEG_CFLAGS)
$(BUILD_DIR)/app/apps/imgtest/imgtest.o: | $(PNG_CONF)
