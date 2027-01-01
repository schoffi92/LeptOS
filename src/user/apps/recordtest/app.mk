# src/user/apps/recordtest/app.mk - this app's own build settings (included
# by src/user/Makefile): libsound's header; it reads what record wrote with
# libaudiodec.so.
APP_LIBS_recordtest := $(AUDIODEC_LIBS)
$(BUILD_DIR)/app/apps/recordtest/%.o: APP_CFLAGS += $(SOUND_CFLAGS)
