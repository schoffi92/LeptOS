# src/user/apps/unzip/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries).
#
# /bin/unzip: zlib (libz.so) does the compression.
APP_LIBS_unzip := $(ZLIB_LIB)
$(BUILD_DIR)/app/apps/unzip/%.o: APP_CFLAGS += -I$(ZLIB_DIR)
