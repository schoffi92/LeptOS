# src/user/apps/libcurltest/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries).
#
# The libcurl test links libcurl and the zlib it uses.
APP_LIBS_libcurltest := $(CURL_LIB) $(ZLIB_LIB)
