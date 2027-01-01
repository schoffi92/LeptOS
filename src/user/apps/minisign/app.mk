# src/user/apps/minisign/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# /bin/minisign: lib/minisig.c and our KDFs (libsign.a) on Monocypher
# (libmonocypher.so). docs/signing.md.
APP_LIBS_minisign := $(MONO_LIB) $(SIGN_LIB)
$(BUILD_DIR)/app/apps/minisign/%.o: APP_CFLAGS += $(MONO_CFLAGS)
