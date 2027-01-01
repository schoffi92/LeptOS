# src/user/apps/cryptotest/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# The signing tools' cryptography: Monocypher (libmonocypher.so) and ours
# (libsign.a: lib/kdf.c, sha256.c, base64.c, bech32.c).
APP_LIBS_cryptotest := $(MONO_LIB) $(SIGN_LIB)
$(BUILD_DIR)/app/apps/cryptotest/%.o: APP_CFLAGS += $(MONO_CFLAGS)
