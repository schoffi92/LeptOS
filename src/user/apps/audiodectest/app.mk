# src/user/apps/audiodectest/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# The libaudiodec test: it decodes with libaudiodec.so and encodes its Ogg
# Vorbis tone with libvorbisenc.so.
APP_LIBS_audiodectest := $(AUDIODEC_LIBS) $(VORBISENC_LIB)
$(BUILD_DIR)/app/apps/audiodectest/%.o: APP_CFLAGS += $(VORBIS_CFLAGS)
