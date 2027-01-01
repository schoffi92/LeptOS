# src/user/apps/git/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# Signed commits and tags (sign.c) use lib/sshsig.c, in libsign.a, on
# Monocypher. docs/git.md, docs/signing.md.
APP_LIBS_git := $(SIGN_LIB) $(MONO_LIB)
$(BUILD_DIR)/app/apps/git/%.o: APP_CFLAGS += $(MONO_CFLAGS)
