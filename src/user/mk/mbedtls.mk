# src/user/mk/mbedtls.mk (included by src/user/Makefile).
#
# Mbed TLS (TLS 1.2/1.3) and TF-PSA-Crypto, its crypto library: unmodified
# upstream, configured by two small files of ours in lib/mbedtls/ (each
# read right after the upstream defaults). Programs see only the public
# headers (MBEDTLS_PUBLIC, on every app's path); the library's own sources
# also need its private ones.
MBEDTLS_DIR     := $(THIRD_PARTY)/mbedtls
MBEDTLS_LIB     := $(BUILD_DIR)/app/lib/libmbedtls.a
MBEDTLS_SRCDIRS := $(MBEDTLS_DIR)/library $(addprefix $(MBEDTLS_DIR)/tf-psa-crypto/, \
                     core platform utilities extras drivers/builtin/src)
MBEDTLS_OBJS    := $(patsubst $(MBEDTLS_DIR)/%.c,$(BUILD_DIR)/app/lib/mbedtls/%.o, \
                     $(foreach d,$(MBEDTLS_SRCDIRS),$(wildcard $(d)/*.c)))
MBEDTLS_PUBLIC  := -I$(MBEDTLS_DIR)/include -I$(MBEDTLS_DIR)/tf-psa-crypto/include \
                   -I$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/include -Ilib/mbedtls \
                   -D'MBEDTLS_USER_CONFIG_FILE="leptos_tls_config.h"' \
                   -D'TF_PSA_CRYPTO_USER_CONFIG_FILE="leptos_crypto_config.h"'
# -fPIC: the same objects make libmbedtls.a and libtls.so (mk/sharedlibs.mk).
MBEDTLS_CFLAGS  := $(addprefix -I,$(MBEDTLS_SRCDIRS) $(MBEDTLS_DIR)/tf-psa-crypto/dispatch) -Wno-unused-parameter -Wno-sign-compare -fPIC

$(BUILD_DIR)/app/lib/mbedtls/%.o: $(MBEDTLS_DIR)/%.c Makefile mk/mbedtls.mk lib/mbedtls/leptos_tls_config.h \
                                  lib/mbedtls/leptos_crypto_config.h
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(MBEDTLS_CFLAGS) -c $< -o $@

$(MBEDTLS_LIB): $(MBEDTLS_OBJS)
	$(AR) rcs $@ $^
