# src/user/apps/virtd/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# The accounts and groups: lib/users.c (libsign.a)
APP_LIBS_virtd := $(SIGN_LIB)
