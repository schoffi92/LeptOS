# src/user/mk/cjson.mk (included by src/user/Makefile).
#
# cJSON: unmodified third-party code, built with the apps' flags (it
# compiles without a warning under -Wall -Wextra).
CJSON_LIB := $(BUILD_DIR)/app/lib/libcjson.a

# -fPIC (after APP_CFLAGS' -fno-pic): the same object makes libcjson.a and
# libcjson.so (mk/sharedlibs.mk).
$(CJSON_LIB): $(THIRD_PARTY)/cJSON/cJSON.c $(THIRD_PARTY)/cJSON/cJSON.h Makefile mk/cjson.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -fPIC -c $< -o $(BUILD_DIR)/app/lib/cJSON.o
	$(AR) rcs $@ $(BUILD_DIR)/app/lib/cJSON.o
