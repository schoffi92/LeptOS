# src/user/apps/gzip/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries).
#
# /bin/gzip: zlib (libz.so) does the compression.
APP_LIBS_gzip := $(ZLIB_LIB)
$(BUILD_DIR)/app/apps/gzip/%.o: APP_CFLAGS += -I$(ZLIB_DIR)
