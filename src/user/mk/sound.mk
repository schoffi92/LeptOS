# src/user/mk/sound.mk (included by src/user/Makefile).
#
# libsound (lib/sound: nodes of a program's own in audiod's graph;
# lsound.h): -fPIC, into libsound.a, which mk/sharedlibs.mk makes
# /lib/libsound.so of, on libc.so alone. lib/audionode.c, which talks to
# audiod, is in it, but only lsound_* can be seen from outside.
SOUND_LIB    := $(BUILD_DIR)/app/lib/libsound.a
SOUND_OBJ    := $(BUILD_DIR)/app/lib/sound/lsound.o $(BUILD_DIR)/app/lib/sound/audionode.o
SOUND_CFLAGS := -Ilib/sound

$(BUILD_DIR)/app/lib/sound/lsound.o: lib/sound/lsound.c lib/sound/lsound.h lib/audionode.h ../include/rat/audio.h Makefile mk/sound.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -fPIC -c $< -o $@
$(BUILD_DIR)/app/lib/sound/audionode.o: lib/audionode.c lib/audionode.h ../include/rat/audio.h Makefile mk/sound.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -fPIC -fvisibility=hidden -c $< -o $@
$(SOUND_LIB): $(SOUND_OBJ)
	$(AR) rcs $@.new $^
	mv $@.new $@
