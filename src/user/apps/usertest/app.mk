# src/user/apps/usertest/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# The accounts' boot test: lib/users.c and lib/auth.c (libsign.a).
APP_LIBS_usertest := $(SIGN_LIB)
