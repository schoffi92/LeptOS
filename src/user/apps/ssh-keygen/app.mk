# src/user/apps/ssh-keygen/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# OpenSSH Ed25519 keys and SSHSIG signatures (lib/sshsig.c, in libsign.a)
# on Monocypher. docs/signing.md.
APP_LIBS_ssh-keygen := $(SIGN_LIB) $(MONO_LIB)
$(BUILD_DIR)/app/apps/ssh-keygen/%.o: APP_CFLAGS += $(MONO_CFLAGS)
