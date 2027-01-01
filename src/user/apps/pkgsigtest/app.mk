# src/user/apps/pkgsigtest/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# The signed-package checks; SHA-256 from libsign.a, to forge a pack.
APP_LIBS_pkgsigtest := $(SIGN_LIB) $(MONO_LIB)
