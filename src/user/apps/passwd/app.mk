# src/user/apps/passwd/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# passwords: lib/users.c, lib/auth.c and PBKDF2 (libsign.a)
APP_LIBS_passwd := $(SIGN_LIB)
