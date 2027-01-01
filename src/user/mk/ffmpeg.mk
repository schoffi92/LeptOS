# src/user/mk/ffmpeg.mk (included by src/user/Makefile, after zlib.mk,
# nasm.mk and dav1d.mk).
#
# FFmpeg (third_party/ffmpeg, 9.1, unmodified; docs/video.md): the
# libraries libavutil, libswresample, libswscale, libavcodec, libavformat,
# libavfilter and libavdevice, shared only. Built and linked by FFmpeg's
# own configure and Makefile (tools/build-ffmpeg.sh), as newlib is, into
# $(FF_OUT); mk/sharedlibs.mk checks them and copies them beside the other
# .so files (/lib/libav*.so, /lib/libsw*.so). Its x86 assembly goes
# through NASM 3.02 (NASM_BIN, mk/nasm.mk); AV1 through libdav1d.so
# (mk/dav1d.mk), which configure finds by its dav1d.pc.
#
#   FF_OUT     FFmpeg's build dir: lib*/lib*.so.<major>, config.h and the
#              generated headers the programs (fftools) compile with
#
# The build is one step (FF_STAMP): configure (only when what it was given
# has changed), then FFmpeg's make, which rebuilds what changed. It needs
# libc.so, libz.so, libdav1d.so, libSDL2.so and crt0_dyn first: configure
# links its test programs as LeptOS programs.
# After replacing third_party/ffmpeg: rm -rf $(FF_OUT).

FF_SRC  := $(THIRD_PARTY)/ffmpeg
FF_OUT   := $(BUILD_DIR)/ffmpeg
FF_STAMP := $(FF_OUT)/built.stamp
FF_NAMES := avutil swresample swscale avcodec avformat avfilter avdevice
# FFmpeg's own .so files, named by their sonames (mk/libversions.mk must
# agree with FFmpeg's version.h: if not, they are not found).
FF_OUT_SO = $(FF_OUT)/lib$(1)/$(call shlib_soname,$(1))

# A POSIX program's flags (APP_CFLAGS), with absolute paths: configure and
# make run in $(FF_OUT). FFmpeg adds its own -std, -O3 and warnings.
FF_CFLAGS := -m64 -fno-stack-protector -fno-asynchronous-unwind-tables \
             -ffunction-sections -fdata-sections \
             -nostdinc -U_FORTIFY_SOURCE $(POSIX_FEATURES) \
             -isystem $(abspath posix/include) -isystem $(NEWLIB_INCLUDE) -isystem $(GCC_INCLUDE) \
             -I$(abspath $(THIRD_PARTY)/zlib)

# What configure's link tests need (order-only: a new libc.so does not
# change what is built; FFmpeg's make sees changed headers by itself).
FF_LINK_NEEDS := $(BUILD_DIR)/libc.so $(BUILD_DIR)/libz.so $(BUILD_DIR)/libdav1d.so \
                 $(BUILD_DIR)/libSDL2.so $(BUILD_DIR)/app/posix/crt0_dyn.asm.o

# What pkg-config tells configure about SDL 2, for ffplay: our SDL's
# headers (SDL_INC, mk/sdl2.mk) and libSDL2.so; libgfx.so too, which
# libSDL2.so needs (named, ld finds libgfx.so.2 by its soname). Beside
# dav1d.pc.
FF_SDL2_PC := $(dir $(DAV1D_PC))sdl2.pc
$(FF_SDL2_PC): mk/ffmpeg.mk $(SDL_DIR)/include/SDL_version.h
	@mkdir -p $(dir $@)
	printf '%s\n' 'Name: sdl2' 'Description: SDL 2 with LeptOS drivers (mk/sdl2.mk)' \
	    "Version: $$(awk '/define SDL_(MAJOR_VERSION|MINOR_VERSION|PATCHLEVEL)/ { printf "%s%s", s, $$3; s = "." }' \
	                 $(SDL_DIR)/include/SDL_version.h)" \
	    'Cflags: -I$(abspath $(SDL_INC))/SDL2' 'Libs: -L$(abspath $(BUILD_DIR)) -lSDL2 -lgfx' > $@

$(FF_STAMP): ../../tools/build-ffmpeg.sh mk/ffmpeg.mk $(FF_SRC)/RELEASE $(NASM_BIN) $(DAV1D_PC) \
             $(FF_SDL2_PC) $(SDL_STAMP) \
             $(SYSROOT)/x86_64-elf/lib/libc.a \
             $(wildcard posix/include/*.h posix/include/*/*.h) | $(FF_LINK_NEEDS)
	+FF_CC=$(CC) FF_CFLAGS='$(FF_CFLAGS)' FF_LD=$(LD) FF_DYN_LDFLAGS='$(DYN_LDFLAGS)' \
	    FF_SO_LDFLAGS='$(SO_LDFLAGS)' \
	    FF_CRT0=$(abspath $(BUILD_DIR)/app/posix/crt0_dyn.asm.o) FF_LIBDIR=$(abspath $(BUILD_DIR)) \
	    FF_LIBGCC=$(LIBGCC) FF_NASM=$(abspath $(NASM_BIN)) FF_PKGCONFIG=$(abspath $(dir $(DAV1D_PC))) \
	    sh ../../tools/build-ffmpeg.sh $(FF_SRC) $(FF_OUT) > $(FF_OUT).log 2>&1 || \
	    { grep -n " error: \|fatal error\|Error [0-9]" $(FF_OUT).log | head -20; tail -5 $(FF_OUT).log; exit 1; }
	touch $@
	@echo "Built FFmpeg's libraries (log: $(FF_OUT).log)"

# The programs, as FFmpeg's make links them (with their symbols:
# mk/drive.mk strips them into /bin/ffmpeg and /bin/ffprobe; ffplay, on
# libSDL2.so, goes into the video player's pack, src/packs/ffplay).
FF_PROGS := ffmpeg ffprobe ffplay
FF_ELFS  := $(FF_PROGS:%=$(BUILD_DIR)/%.elf)
$(FF_PROGS:%=$(FF_OUT)/%_g): $(FF_STAMP) ;
$(FF_ELFS): $(BUILD_DIR)/%.elf: $(FF_OUT)/%_g
	cp $< $@
	@echo "Built $@ (FFmpeg's $*)"
all: $(FF_ELFS)
