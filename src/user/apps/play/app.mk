# src/user/apps/play/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries).
#
# play decodes with libaudiodec.so (lib/audiodec.h), which uses
# libvorbisfile.so.
APP_LIBS_play := $(AUDIODEC_LIBS)
