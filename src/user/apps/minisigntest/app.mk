# src/user/apps/minisigntest/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# The minisign checks: lib/minisig.c (in libsign.a) on Monocypher.
APP_LIBS_minisigntest := $(MONO_LIB) $(SIGN_LIB)
$(BUILD_DIR)/app/apps/minisigntest/%.o: APP_CFLAGS += $(MONO_CFLAGS)
