# src/user/apps/screenshot/app.mk - this app's own build settings (included
# by src/user/Makefile, after the libraries).
#
# screenshot: the pixels from the display server (libgfx), written as PNG
# by libimage.so.
APP_LIBS_screenshot := $(IMAGE_LIBS)
