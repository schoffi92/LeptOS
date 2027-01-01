# src/user/apps/usermod/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# administrators: lib/users.c (libsign.a)
APP_LIBS_usermod := $(SIGN_LIB)
