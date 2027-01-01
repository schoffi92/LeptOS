# src/user/mk/unz.mk (included by src/user/Makefile, after zlib.mk).
#
# lib/unz: one reader for gzip, bzip2 and xz files (lib/unz/unz.h), and the
# command line bzip2 and xz share (zcmd.c); for tar, bzip2 and xz. In one
# static library with the two decoders only it uses, both unmodified:
#
#   bzip2        third_party/bzip2 (libbz2): both ways
#   XZ Embedded  third_party/xz-embedded: expands only. Its switches: files
#                of several streams, the CRC64 and SHA-256 checks (xz writes
#                CRC64), the filters xz has for x86-64 and ARM64 programs.
#
# zlib comes from libz.so (ZLIB_LIB).
BZIP2_DIR  := $(THIRD_PARTY)/bzip2
XZE_DIR    := $(THIRD_PARTY)/xz-embedded
UNZ_LIB    := $(BUILD_DIR)/app/lib/libunz.a
UNZ_GEN    := $(BUILD_DIR)/app/lib/unz
UNZ_CFLAGS := -I$(BZIP2_DIR) -I$(XZE_DIR)/linux/include/linux -I$(XZE_DIR)/userspace -I$(ZLIB_DIR) \
              -DXZ_DEC_CONCATENATED -DXZ_USE_CRC64 -DXZ_USE_SHA256 -DXZ_DEC_X86 -DXZ_DEC_ARM64
UNZ_OBJS   := $(UNZ_GEN)/unz.o $(UNZ_GEN)/zcmd.o \
              $(patsubst $(BZIP2_DIR)/%.c,$(UNZ_GEN)/bz/%.o,$(wildcard $(BZIP2_DIR)/*.c)) \
              $(patsubst $(XZE_DIR)/linux/lib/xz/%.c,$(UNZ_GEN)/xz/%.o,$(wildcard $(XZE_DIR)/linux/lib/xz/*.c))
UNZ_WARN   := -Wno-implicit-fallthrough -Wno-unused-parameter -Wno-sign-compare

$(UNZ_GEN)/%.o: lib/unz/%.c mk/unz.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(UNZ_CFLAGS) -c $< -o $@
$(UNZ_GEN)/bz/%.o: $(BZIP2_DIR)/%.c mk/unz.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(UNZ_CFLAGS) $(UNZ_WARN) -c $< -o $@
$(UNZ_GEN)/xz/%.o: $(XZE_DIR)/linux/lib/xz/%.c mk/unz.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(UNZ_CFLAGS) $(UNZ_WARN) -c $< -o $@
$(UNZ_LIB): $(UNZ_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
