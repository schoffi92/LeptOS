# src/user/apps/tar/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries).
#
# /bin/tar: lib/unz (mk/unz.mk) reads and writes compressed files, with zlib
# (libz.so) for gzip's.
APP_LIBS_tar := $(UNZ_LIB) $(ZLIB_LIB)
