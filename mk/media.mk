# mk/media.mk - test clips for FFmpeg (docs/video.md): `make media-samples`.
#
# The clips are made on the build machine (tools/make-media.sh: its own
# ffmpeg encodes them, `sudo apt install ffmpeg`) into $(MEDIA_DIR), with
# reference outputs from FFmpeg 9.1 built for the build machine
# ($(HOST_FFMPEG), tools/build-ffmpeg.sh with FF_HOST=1). They are not
# part of the repository and not needed for a build: when they are there,
# the tests pack carries them in share/media (/apps/tests/share/media),
# and fftest decodes each and compares with the reference.

MEDIA_DIR    := $(BUILD_DIR)/media
FF_HOST_OUT  := $(BUILD_DIR)/ffmpeg-host
HOST_FFMPEG  := $(FF_HOST_OUT)/ffmpeg
# NASM, as src/user/mk/nasm.mk builds it, and dav1d for Linux (with its
# dav1d.pc), as src/user/mk/dav1d.mk does (the user sub-make).
MEDIA_NASM   := $(BUILD_DIR)/user/host/nasm/nasm
MEDIA_DAV1D  := $(BUILD_DIR)/user/host/dav1d

.PHONY: media-samples
media-samples: user
	$(MAKE) -C src/user BUILD_DIR=$(abspath $(BUILD_DIR))/user SYSROOT=$(abspath $(SYSROOT)) dav1d-host
	FF_HOST=1 FF_NASM=$(abspath $(MEDIA_NASM)) FF_PKGCONFIG=$(abspath $(MEDIA_DAV1D))/pc \
	    sh tools/build-ffmpeg.sh third_party/ffmpeg $(FF_HOST_OUT) > $(FF_HOST_OUT).log 2>&1 || \
	    { tail -20 $(FF_HOST_OUT).log; exit 1; }
	sh tools/make-media.sh $(abspath $(HOST_FFMPEG)) $(MEDIA_DIR)

# In the tests pack (src/packs/tests/pack.mk), if they have been made: this
# file is included before the packs, so the list is known there.
MEDIA_FILES := $(wildcard $(MEDIA_DIR)/list $(MEDIA_DIR)/*.*)
