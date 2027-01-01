# src/user/mk/curl.mk (included by src/user/Makefile).
#
# libcurl: curl's library (not its command: /bin/curl is ours, on lib/httpc),
# unmodified upstream (third_party/curl), configured by lib/curl/curl_config.h.
# For NetSurf: http and https over Mbed TLS (curl's own backend). Its public
# headers (<curl/curl.h>) are on every app's include path; the library is
# linked only into the apps that name it (APP_LIBS_<app>, in apps/<app>/app.mk).
# Uses zlib (mk/zlib.mk, included before this).
CURL_DIR     := $(THIRD_PARTY)/curl
CURL_LIB     := $(BUILD_DIR)/app/lib/libcurl.a
CURL_OBJS    := $(patsubst $(CURL_DIR)/lib/%.c,$(BUILD_DIR)/app/lib/curl/%.o,$(shell find $(CURL_DIR)/lib -name '*.c'))
CURL_CFLAGS  := -Ilib/curl -I$(CURL_DIR)/lib -I$(ZLIB_DIR) -DHAVE_CONFIG_H -DBUILDING_LIBCURL -DCURL_STATICLIB \
                -Wno-unused-parameter -Wno-sign-compare

# -fPIC (after APP_CFLAGS' -fno-pic): the same objects make libcurl.a and
# libcurl.so (mk/sharedlibs.mk).
$(BUILD_DIR)/app/lib/curl/%.o: $(CURL_DIR)/lib/%.c Makefile mk/curl.mk lib/curl/curl_config.h
	@mkdir -p $(dir $@)
	$(CC) $(CURL_CFLAGS) $(APP_CFLAGS) -fPIC -c $< -o $@

$(CURL_LIB): $(CURL_OBJS)
	$(AR) rcs $@ $^
