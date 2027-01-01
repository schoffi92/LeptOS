# src/user/mk/sdl2.mk (included by src/user/Makefile).
#
# SDL 2 (unmodified, third_party/SDL2), with our own drivers in lib/sdl2:
# /lib/libSDL2.so (mk/sharedlibs.mk). See docs/sdl2.md.
#
# SDL's headers include "SDL_config.h", which a build writes. They are
# copied with ours (lib/sdl2/SDL_config.h) into one folder, SDL_INC/SDL2:
# SDL and the programs using it compile against that copy, the devroot
# ships it as /usr/include/SDL2, and SDL's own generic SDL_config.h is
# never seen.
#
# The sources: SDL's generic core, and of its backends only those
# SDL_config.h chooses (pthreads, Unix timers, dlopen, the Unix locale, the
# software renderer, the dummy haptic/sensor/misc). Video, audio, joysticks
# and the filesystem paths are ours. SDL is built as a plain Unix: the
# compiler's Linux macros are taken away, so no Linux-only path (evdev,
# udev, ALSA...) is chosen.
#
# -fPIC (after APP_CFLAGS' -fno-pic): one archive for libSDL2.so.
SDL_DIR    := $(THIRD_PARTY)/SDL2
SDL_LIB    := $(BUILD_DIR)/app/lib/libSDL2.a
SDL_INC    := $(BUILD_DIR)/app/lib/sdl2/include
SDL_STAMP  := $(SDL_INC)/SDL2/.stamp

SDL_SUBDIRS := atomic audio cpuinfo dynapi events file haptic haptic/dummy hidapi joystick \
               libm loadso/dlopen locale locale/unix misc misc/dummy power \
               render render/software sensor sensor/dummy stdlib thread thread/pthread \
               timer timer/unix video video/yuv2rgb
SDL_SRC    := $(wildcard $(SDL_DIR)/src/*.c) $(foreach d,$(SDL_SUBDIRS),$(wildcard $(SDL_DIR)/src/$(d)/*.c))
SDL_OBJS   := $(patsubst $(SDL_DIR)/src/%.c,$(BUILD_DIR)/app/lib/sdl2/src/%.o,$(SDL_SRC))
SDL_OURS   := SDL_leptosvideo SDL_leptosaudio SDL_leptosfilesystem SDL_leptosjoystick
SDL_OBJS   += $(SDL_OURS:%=$(BUILD_DIR)/app/lib/sdl2/leptos/%.o) $(BUILD_DIR)/app/lib/sdl2/leptos/keymap.o

# For programs: #include "SDL.h" (with -I$(SDL_INC)/SDL2, as sdl2-config
# says on Linux) or <SDL2/SDL.h>.
SDL_CFLAGS := -I$(SDL_INC)/SDL2
SDL_BUILD_CFLAGS := $(SDL_CFLAGS) -I$(SDL_DIR)/src -U__linux__ -U__linux -Ulinux -U__gnu_linux__ \
                    -fPIC -Wno-unused-parameter -Wno-sign-compare -Wno-implicit-fallthrough \
                    -Wno-missing-field-initializers -Wno-old-style-declaration

$(SDL_STAMP): $(wildcard $(SDL_DIR)/include/*.h) lib/sdl2/SDL_config.h mk/sdl2.mk
	@rm -rf $(SDL_INC)
	@mkdir -p $(SDL_INC)/SDL2
	cp $(SDL_DIR)/include/*.h $(SDL_INC)/SDL2/
	cp lib/sdl2/SDL_config.h $(SDL_INC)/SDL2/SDL_config.h
	@touch $@

$(BUILD_DIR)/app/lib/sdl2/src/%.o: $(SDL_DIR)/src/%.c $(SDL_STAMP) Makefile mk/sdl2.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(SDL_BUILD_CFLAGS) -c $< -o $@

# Our drivers: the video driver's OpenGL is libGL's <GL/lept.h>, and the audio
# driver's recording libsound's <lsound.h> (their types; the functions they dlopen).
$(BUILD_DIR)/app/lib/sdl2/leptos/%.o: lib/sdl2/%.c $(SDL_STAMP) Makefile mk/sdl2.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(SDL_BUILD_CFLAGS) -Ilib/gl -Ilib/sound -c $< -o $@

# The keyboard layouts, for SDL's key codes: libSDL2.so's own, not exported.
$(BUILD_DIR)/app/lib/sdl2/leptos/keymap.o: lib/keymap.c Makefile mk/sdl2.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -fPIC -fvisibility=hidden -c $< -o $@

$(SDL_LIB): $(SDL_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
