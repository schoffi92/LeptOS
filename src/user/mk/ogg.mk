# src/user/mk/ogg.mk (included by src/user/Makefile).
#
# libogg 1.3.6 and libvorbis 1.3.7 (Xiph.Org, unmodified): the Ogg
# container and the Vorbis audio codec. Four archives, as the four
# libraries Xiph's build makes (mk/sharedlibs.mk makes each a .so):
#
#   libogg.a         Ogg pages and packets, bit packing
#   libvorbis.a      the Vorbis codec: decoding (synthesis) and the analysis
#                    the encoder uses
#   libvorbisfile.a  reading .ogg files or streams: seeking, decoding to PCM
#   libvorbisenc.a   setting up the encoder (quality or bitrate modes)
#
# lib/ogg holds the config_types.h libogg's configure would write. -fPIC
# (after APP_CFLAGS' -fno-pic): one archive serves static programs and the
# shared libraries.
OGG_DIR        := $(THIRD_PARTY)/libogg
VORBIS_DIR     := $(THIRD_PARTY)/libvorbis
OGG_CFLAGS     := -Ilib/ogg -I$(OGG_DIR)/include
VORBIS_CFLAGS  := $(OGG_CFLAGS) -I$(VORBIS_DIR)/include

OGG_LIB        := $(BUILD_DIR)/app/lib/libogg.a
VORBIS_LIB     := $(BUILD_DIR)/app/lib/libvorbis.a
VORBISFILE_LIB := $(BUILD_DIR)/app/lib/libvorbisfile.a
VORBISENC_LIB  := $(BUILD_DIR)/app/lib/libvorbisenc.a

OGG_OBJS    := $(BUILD_DIR)/app/lib/ogg/bitwise.o $(BUILD_DIR)/app/lib/ogg/framing.o
# libvorbis_la_SOURCES in Xiph's lib/Makefile.am.
VORBIS_OBJS := $(addprefix $(BUILD_DIR)/app/lib/vorbis/,$(addsuffix .o,mdct smallft block envelope \
                 window lsp lpc analysis synthesis psy info floor1 floor0 res0 mapping0 registry \
                 codebook sharedbook lookup bitrate))

$(BUILD_DIR)/app/lib/ogg/%.o: $(OGG_DIR)/src/%.c lib/ogg/ogg/config_types.h Makefile mk/ogg.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(OGG_CFLAGS) -fPIC -c $< -o $@

# HAVE_ALLOCA_H: newlib has alloca.h (lib/os.h). The codec's own code has
# unused parameters and mixed-sign comparisons under -Wextra: not ours to
# change.
$(BUILD_DIR)/app/lib/vorbis/%.o: $(VORBIS_DIR)/lib/%.c lib/ogg/ogg/config_types.h Makefile mk/ogg.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(VORBIS_CFLAGS) -I$(VORBIS_DIR)/lib -DHAVE_ALLOCA_H -fPIC \
	    -Wno-unused-parameter -Wno-sign-compare -Wno-unused-variable -Wno-unused-but-set-variable \
	    -Wno-implicit-fallthrough -Wno-misleading-indentation -c $< -o $@

$(OGG_LIB): $(OGG_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
$(VORBIS_LIB): $(VORBIS_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
$(VORBISFILE_LIB): $(BUILD_DIR)/app/lib/vorbis/vorbisfile.o
	$(AR) rcs $@.new $^
	mv $@.new $@
$(VORBISENC_LIB): $(BUILD_DIR)/app/lib/vorbis/vorbisenc.o
	$(AR) rcs $@.new $^
	mv $@.new $@
