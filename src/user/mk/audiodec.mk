# src/user/mk/audiodec.mk (included by src/user/Makefile, after ogg.mk).
#
# audiodec: our sound-file decoder (lib/audiodec.c, lib/audiodec.h), WAV,
# MP3, FLAC and Ogg Vorbis behind one interface: /lib/libaudiodec.so
# (mk/sharedlibs.mk). It carries the dr_mp3 and dr_flac implementations
# (third_party/dr_libs) and decodes Vorbis with libvorbisfile. -fPIC: one
# archive for the shared library and for static programs.
AUDIODEC_LIB  := $(BUILD_DIR)/app/lib/libaudiodec.a
AUDIODEC_OBJ  := $(BUILD_DIR)/app/lib/audiodec/audiodec.o
# What a program using it links, static: the library and what it uses.
AUDIODEC_LIBS := $(AUDIODEC_LIB) $(VORBISFILE_LIB) $(VORBIS_LIB) $(OGG_LIB)

$(AUDIODEC_OBJ): lib/audiodec.c lib/audiodec.h Makefile mk/audiodec.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(VORBIS_CFLAGS) -I$(THIRD_PARTY)/dr_libs -fPIC -Wno-unused-variable -c $< -o $@
$(AUDIODEC_LIB): $(AUDIODEC_OBJ)
	$(AR) rcs $@.new $^
	mv $@.new $@
