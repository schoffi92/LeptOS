# src/user/apps/soundctl/app.mk - this app's own build settings (included by
# src/user/Makefile): the calls to audiod behind libsound, for their exact
# errors.
APP_LIBS_soundctl := $(BUILD_DIR)/app/lib/sound/audionode.o
