# src/user/mk/miniz.mk (included by src/user/Makefile).
#
# miniz: single-file zip/inflate (unmodified upstream), for reading .epub and
# other zip archives. No stdio (we feed it bytes), no time, read-only.
MINIZ_DIR    := $(THIRD_PARTY)/miniz
MINIZ_LIB    := $(BUILD_DIR)/app/lib/libminiz.a
MINIZ_CFLAGS := -DMINIZ_NO_STDIO -DMINIZ_NO_TIME -DMINIZ_NO_ARCHIVE_WRITING_APIS \
                -Wno-unused -Wno-sign-compare -Wno-type-limits

$(MINIZ_LIB): $(MINIZ_DIR)/miniz.c $(MINIZ_DIR)/miniz.h Makefile mk/miniz.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(MINIZ_CFLAGS) -c $< -o $(BUILD_DIR)/app/lib/miniz.o
	$(AR) rcs $@ $(BUILD_DIR)/app/lib/miniz.o
