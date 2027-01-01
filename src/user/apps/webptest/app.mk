# src/user/apps/webptest/app.mk - this app's own build settings (included
# by src/user/Makefile, after the libraries).
#
# The WebP test: libwebpmux.so and libwebpdemux.so, on libwebp.so and
# libsharpyuv.so.
APP_LIBS_webptest := $(WEBPMUX_LIB) $(WEBPDEMUX_LIB) $(WEBP_LIB) $(SHARPYUV_LIB)
$(BUILD_DIR)/app/apps/webptest/%.o: APP_CFLAGS += $(WEBP_CFLAGS)
