# src/user/mk/zlib.mk (included by src/user/Makefile).
#
# zlib (third_party/zlib, unmodified): libcurl inflates compressed
# responses with it, NetSurf reads its Messages through gzopen, libpng
# needs it too. (libgit2 keeps miniz: the two do not meet, miniz's names are
# mz_*.) A program linking libcurl links this too.
ZLIB_DIR  := $(THIRD_PARTY)/zlib
ZLIB_LIB  := $(BUILD_DIR)/app/lib/libz.a
ZLIB_OBJS := $(patsubst $(ZLIB_DIR)/%.c,$(BUILD_DIR)/app/lib/zlib/%.o,$(wildcard $(ZLIB_DIR)/*.c))

# -fPIC: the same objects make libz.a and libz.so (mk/sharedlibs.mk).
$(BUILD_DIR)/app/lib/zlib/%.o: $(ZLIB_DIR)/%.c Makefile mk/zlib.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -fPIC -DHAVE_UNISTD_H -DHAVE_STDARG_H -Wno-implicit-fallthrough -c $< -o $@
$(ZLIB_LIB): $(ZLIB_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
