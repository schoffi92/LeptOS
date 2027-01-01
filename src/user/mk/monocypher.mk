# src/user/mk/monocypher.mk (included by src/user/Makefile, before the
# programs' rules: it adds to LIB_OBJS).
#
# Monocypher 4.0.3 (third_party/monocypher, unmodified): the public-key
# cryptography of the signing tools (docs/signing.md). The core
# (monocypher.c: X25519, BLAKE2b, ChaCha20-Poly1305, Argon2) and the
# optional monocypher-ed25519.c (RFC 8032 Ed25519, SHA-512), as upstream's
# makefile builds them into one library. It calls nothing from a C
# library, so it is built three ways:
#
#   MONO_LIB      libmonocypher.a, -fPIC, for POSIX apps (and
#                 mk/sharedlibs.mk makes /lib/libmonocypher.so of it)
#   native        freestanding objects added to LIB_OBJS, for native
#                 programs (pkg verifies package signatures with them)
#   build machine mk/tools.mk compiles the same files into mkpack
#
# SIGN_LIB is ours, beside it: lib/sha256.c, lib/kdf.c (HMAC, HKDF,
# scrypt), lib/base64.c, lib/bech32.c, lib/minisig.c, lib/age.c and
# lib/sshsig.c (the last two POSIX only: they use stdio), lib/auth.c and
# lib/users.c (passwords and accounts), built for POSIX apps (native
# programs get the others as part of lib/ anyway).
MONO_DIR      := $(THIRD_PARTY)/monocypher/src
MONO_CFLAGS   := -I$(MONO_DIR) -I$(MONO_DIR)/optional
MONO_SRC      := $(MONO_DIR)/monocypher.c $(MONO_DIR)/optional/monocypher-ed25519.c
MONO_LIB      := $(BUILD_DIR)/app/lib/libmonocypher.a
MONO_OBJS     := $(patsubst $(MONO_DIR)/%.c,$(BUILD_DIR)/app/lib/monocypher/%.o,$(MONO_SRC))
MONO_NATIVE_OBJS := $(patsubst $(MONO_DIR)/%.c,$(BUILD_DIR)/lib/monocypher/%.o,$(MONO_SRC))
LIB_OBJS      += $(MONO_NATIVE_OBJS)

$(BUILD_DIR)/app/lib/monocypher/%.o: $(MONO_DIR)/%.c $(MONO_DIR)/monocypher.h Makefile mk/monocypher.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(MONO_CFLAGS) -fPIC -c $< -o $@
$(BUILD_DIR)/lib/monocypher/%.o: $(MONO_DIR)/%.c $(MONO_DIR)/monocypher.h Makefile mk/monocypher.mk
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(MONO_CFLAGS) -c $< -o $@
$(MONO_LIB): $(MONO_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@

SIGN_SRC  := lib/sha256.c lib/kdf.c lib/base64.c lib/bech32.c lib/minisig.c lib/age.c lib/sshsig.c \
             lib/auth.c lib/users.c
# lib/minisig.c (minisign's formats) calls Monocypher, so the native build
# of lib/ needs its headers too; the loader (ld.so) leaves minisig.c out.
$(BUILD_DIR)/lib/minisig.o: CFLAGS += $(MONO_CFLAGS)
# pkg checks package signatures (BLAKE2b of SHA256SUMS, lib/minisig.c).
$(BUILD_DIR)/programs/pkg/pkg.o: CFLAGS += $(MONO_CFLAGS)
SIGN_LIB  := $(BUILD_DIR)/app/lib/libsign.a
SIGN_OBJS := $(patsubst lib/%.c,$(BUILD_DIR)/app/lib/sign/%.o,$(SIGN_SRC))
$(BUILD_DIR)/app/lib/sign/%.o: lib/%.c Makefile mk/monocypher.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(MONO_CFLAGS) -c $< -o $@
$(SIGN_LIB): $(SIGN_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
