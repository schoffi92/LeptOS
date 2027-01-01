# src/user/apps/age-keygen/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# age v1 (lib/age.c, in libsign.a) on Monocypher. docs/signing.md.
APP_LIBS_age-keygen := $(SIGN_LIB) $(MONO_LIB)
$(BUILD_DIR)/app/apps/age-keygen/%.o: APP_CFLAGS += $(MONO_CFLAGS)
