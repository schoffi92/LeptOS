# src/user/mk/jpeg.mk (included by src/user/Makefile).
#
# IJG libjpeg 9f (unmodified), configured by lib/jpeg/jconfig.h, with the
# memory manager that keeps everything in memory (jmemnobs.c).
JPEG_DIR    := $(THIRD_PARTY)/libjpeg
JPEG_LIB    := $(BUILD_DIR)/app/lib/libjpeg.a
JPEG_OBJS   := $(patsubst $(JPEG_DIR)/%.c,$(BUILD_DIR)/app/lib/jpeg/%.o,$(wildcard $(JPEG_DIR)/*.c))
JPEG_CFLAGS := -Ilib/jpeg -I$(JPEG_DIR)

# -fPIC (after APP_CFLAGS' -fno-pic): the same objects make libjpeg.a and
# libjpeg.so (mk/sharedlibs.mk).
$(BUILD_DIR)/app/lib/jpeg/%.o: $(JPEG_DIR)/%.c lib/jpeg/jconfig.h Makefile mk/jpeg.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(JPEG_CFLAGS) -Wno-unused-parameter -Wno-implicit-fallthrough -Wno-sign-compare \
	    -Wno-shift-negative-value -fPIC -c $< -o $@
$(JPEG_LIB): $(JPEG_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
