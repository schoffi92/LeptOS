# src/user/apps/clip/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries).
#
# clip: images are read and written by libimage.so.
APP_LIBS_clip := $(IMAGE_LIBS)
