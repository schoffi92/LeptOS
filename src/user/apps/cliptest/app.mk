# src/user/apps/cliptest/app.mk - this app's own build settings (included
# by src/user/Makefile, after the libraries).
#
# The clipboard test compares images through libimage.so.
APP_LIBS_cliptest := $(IMAGE_LIBS)
