# src/user/apps/userdel/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# removing accounts: lib/users.c (libsign.a)
APP_LIBS_userdel := $(SIGN_LIB)
