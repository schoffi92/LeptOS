# src/user/mk/image.mk (included by src/user/Makefile, after webp.mk).
#
# image: our image loader (lib/image.c, lib/image.h), PNG, JPEG, GIF, BMP,
# TGA, PNM and WebP behind one call: /lib/libimage.so (mk/sharedlibs.mk).
# It carries the stb_image implementation (third_party/stb) and decodes
# WebP with libwebp, animations' first frames with libwebpdemux; it writes
# PNG with zlib. -fPIC: one archive for the shared library and for static
# programs.
IMAGE_LIB  := $(BUILD_DIR)/app/lib/libimage.a
IMAGE_OBJ  := $(BUILD_DIR)/app/lib/image/image.o
# What a program using it links, static: the library and what it uses.
IMAGE_LIBS := $(IMAGE_LIB) $(WEBPDEMUX_LIB) $(WEBP_LIB) $(SHARPYUV_LIB) $(ZLIB_LIB)

$(IMAGE_OBJ): lib/image.c lib/image.h Makefile mk/image.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(WEBP_CFLAGS) -I$(THIRD_PARTY)/stb -I$(ZLIB_DIR) -fPIC -c $< -o $@
$(IMAGE_LIB): $(IMAGE_OBJ)
	$(AR) rcs $@.new $^
	mv $@.new $@
