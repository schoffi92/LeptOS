# src/user/mk/nasm.mk (included by src/user/Makefile, before dav1d.mk and
# ffmpeg.mk, whose rules need NASM_BIN).
#
# NASM 3.02 (third_party/nasm, unmodified), built for this machine: the
# assembler for dav1d's and FFmpeg's x86 code (AVX2, AVX-512), which needs
# newer than the 2.14 Ubuntu 20.04 has. Our own .asm files keep the
# system's nasm ($(NASM), the Makefile). Its build runs perl (to generate
# tables), into the build dir: the source tree stays as it is.
#
# It is built from a copy there whose files all have one time. NASM comes with
# its generated files; in a fresh clone some are a moment older than what they
# are made from, and make would make those again, from others it then looks for
# in the build dir and not in the source. version.mac it always reads from the
# build dir, so that gets a copy.

NASM_SRC := $(THIRD_PARTY)/nasm
NASM_OUT := $(BUILD_DIR)/host/nasm
NASM_BIN := $(NASM_OUT)/nasm

$(NASM_BIN): $(NASM_SRC)/version mk/nasm.mk
	rm -rf $(NASM_OUT)
	mkdir -p $(NASM_OUT)
	cp -r $(NASM_SRC) $(NASM_OUT)/src
	find $(NASM_OUT)/src -exec touch -h -d 2026-01-01 {} +
	cd $(NASM_OUT) && CC=gcc sh src/configure > configure.out 2>&1 || \
	    { tail -20 $(NASM_OUT)/configure.out; exit 1; }
	cp -p $(NASM_OUT)/src/version.mac $(NASM_OUT)/
	+$(MAKE) -C $(NASM_OUT) nasm > $(NASM_OUT)/make.out 2>&1 || { tail -30 $(NASM_OUT)/make.out; exit 1; }
	@echo "Built $@ ($$($@ -v))"
