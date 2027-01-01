# src/user/mk/net.mk (included by src/user/Makefile).
#
# Our own network libraries, over Mbed TLS.
#
# The HTTP client and the TLS layer: an archive, not part of POSIX_OBJS,
# so only the programs that fetch URLs carry them (and Mbed TLS with them).
NET_LIB     := $(BUILD_DIR)/app/lib/libnet.a
NET_OBJS    := $(BUILD_DIR)/app/lib/httpc.o $(BUILD_DIR)/app/lib/tls.o
# The OpenSSL API subset over Mbed TLS (lib/ossl), for programs written for
# OpenSSL: their #include <openssl/ssl.h> finds lib/ossl/include.
OSSL_LIB    := $(BUILD_DIR)/app/lib/libossl.a
OSSL_OBJS   := $(BUILD_DIR)/app/lib/ossl/ossl.o

# -fPIC: the same objects make the archives and libtls.so (mk/sharedlibs.mk).
# (They are built by the Makefile's rule for lib/; naming this file makes a
# change here rebuild them.)
$(NET_OBJS) $(OSSL_OBJS): APP_CFLAGS += -fPIC
$(NET_OBJS) $(OSSL_OBJS): mk/net.mk

$(NET_LIB): $(NET_OBJS)
	$(AR) rcs $@ $^

$(OSSL_LIB): $(OSSL_OBJS)
	$(AR) rcs $@ $^
