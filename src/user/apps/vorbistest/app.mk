# src/user/apps/vorbistest/app.mk - this app's own build settings (included
# by src/user/Makefile, after the libraries).
#
# The Ogg Vorbis test: libvorbisenc.so and libvorbisfile.so, on
# libvorbis.so and libogg.so. <vorbis/vorbisfile.h> defines static
# ov_callbacks tables (OV_CALLBACKS_DEFAULT, ...) that a program using its
# own callbacks leaves unused: -Wno-unused-variable.
APP_LIBS_vorbistest := $(VORBISENC_LIB) $(VORBISFILE_LIB) $(VORBIS_LIB) $(OGG_LIB)
$(BUILD_DIR)/app/apps/vorbistest/%.o: APP_CFLAGS += $(VORBIS_CFLAGS) -Wno-unused-variable
