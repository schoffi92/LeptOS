# src/user/mk/png.mk (included by src/user/Makefile).
#
# libpng 1.6 (unmodified), on zlib (mk/zlib.mk), with its stock
# configuration (scripts/pnglibconf.h.prebuilt, staged as pnglibconf.h).
PNG_DIR    := $(THIRD_PARTY)/libpng
PNG_LIB    := $(BUILD_DIR)/app/lib/libpng.a
PNG_OBJS   := $(patsubst $(PNG_DIR)/%.c,$(BUILD_DIR)/app/lib/png/%.o,$(wildcard $(PNG_DIR)/*.c))
PNG_GEN    := $(BUILD_DIR)/app/lib/png/include
PNG_CONF   := $(PNG_GEN)/pnglibconf.h
PNG_CFLAGS := -I$(PNG_DIR) -I$(PNG_GEN) -I$(ZLIB_DIR)

$(PNG_CONF): $(PNG_DIR)/scripts/pnglibconf.h.prebuilt
	@mkdir -p $(dir $@)
	cp $< $@
# -fPIC (after APP_CFLAGS' -fno-pic): the same objects make libpng.a and
# libpng.so (mk/sharedlibs.mk).
$(BUILD_DIR)/app/lib/png/%.o: $(PNG_DIR)/%.c Makefile mk/png.mk | $(PNG_CONF)
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(PNG_CFLAGS) -fPIC -c $< -o $@
$(PNG_LIB): $(PNG_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
