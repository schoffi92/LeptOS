# src/user/apps/zip/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries).
#
# /bin/zip: zlib (libz.so) does the compression.
APP_LIBS_zip := $(ZLIB_LIB)
$(BUILD_DIR)/app/apps/zip/%.o: APP_CFLAGS += -I$(ZLIB_DIR)
