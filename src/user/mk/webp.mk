# src/user/mk/webp.mk (included by src/user/Makefile, before netsurf.mk,
# which uses WEBP_CFLAGS).
#
# libwebp 1.6.0 (Google, unmodified): the WebP image format. Four
# archives, as the libraries upstream's build makes (mk/sharedlibs.mk makes
# each a .so):
#
#   libsharpyuv.a  RGB to YUV conversion, for the encoder
#   libwebp.a      decoding and encoding, lossy (VP8) and lossless (VP8L),
#                  with alpha
#   libwebpdemux.a reading the container: animation frames, ICC/EXIF/XMP
#   libwebpmux.a   writing it: animations (WebPAnimEncoder), metadata
#
# The SSE2 code is built (every x86-64 has it); the SSE4.1, NEON and MIPS
# files compile to nothing without their compiler flags. No threads
# (WEBP_USE_THREAD is not defined). -fPIC (after APP_CFLAGS' -fno-pic): one
# archive serves static programs and the shared libraries.
WEBP_DIR       := $(THIRD_PARTY)/libwebp
WEBP_CFLAGS    := -I$(WEBP_DIR)/src
SHARPYUV_LIB   := $(BUILD_DIR)/app/lib/libsharpyuv.a
WEBP_LIB       := $(BUILD_DIR)/app/lib/libwebp.a
WEBPDEMUX_LIB  := $(BUILD_DIR)/app/lib/libwebpdemux.a
WEBPMUX_LIB    := $(BUILD_DIR)/app/lib/libwebpmux.a

webp_objs = $(patsubst $(WEBP_DIR)/%.c,$(BUILD_DIR)/app/lib/webp/%.o,$(wildcard $(addprefix $(WEBP_DIR)/,$(addsuffix /*.c,$(1)))))
SHARPYUV_OBJS  := $(call webp_objs,sharpyuv)
WEBP_OBJS      := $(call webp_objs,src/dec src/enc src/dsp src/utils)
WEBPDEMUX_OBJS := $(call webp_objs,src/demux)
WEBPMUX_OBJS   := $(call webp_objs,src/mux)

# Its sources include each other as "src/dec/...", "sharpyuv/...": from
# the top of the tree.
$(BUILD_DIR)/app/lib/webp/%.o: $(WEBP_DIR)/%.c Makefile mk/webp.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -I$(WEBP_DIR) $(WEBP_CFLAGS) -fPIC -Wno-unused-parameter -Wno-sign-compare \
	    -Wno-implicit-fallthrough -c $< -o $@

$(SHARPYUV_LIB): $(SHARPYUV_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
$(WEBP_LIB): $(WEBP_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
$(WEBPDEMUX_LIB): $(WEBPDEMUX_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
$(WEBPMUX_LIB): $(WEBPMUX_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
