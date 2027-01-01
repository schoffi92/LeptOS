# src/user/apps/useradd/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# new accounts: lib/users.c (libsign.a)
APP_LIBS_useradd := $(SIGN_LIB)
