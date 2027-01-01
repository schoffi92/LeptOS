# src/user/apps/fttest/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries).
#
# The FreeType test: libfreetype.so, which uses libz.so and libpng.so.
APP_LIBS_fttest := $(FT_LIB) $(PNG_LIB) $(ZLIB_LIB)
$(BUILD_DIR)/app/apps/fttest/%.o: APP_CFLAGS += $(FT_CFLAGS) -I$(ZLIB_DIR)
