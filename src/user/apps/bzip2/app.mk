# src/user/apps/bzip2/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries).
#
# /bin/bzip2: lib/unz (mk/unz.mk) reads and writes compressed files, with zlib
# (libz.so) for gzip's.
APP_LIBS_bzip2 := $(UNZ_LIB) $(ZLIB_LIB)
