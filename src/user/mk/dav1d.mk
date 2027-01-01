# src/user/mk/dav1d.mk (included by src/user/Makefile, after nasm.mk and
# before ffmpeg.mk).
#
# dav1d 1.5.5 (third_party/dav1d, VideoLAN, unmodified): the AV1 video
# decoder, libdav1d.so (mk/sharedlibs.mk), which FFmpeg's libavcodec uses
# for AV1 (docs/video.md). Upstream builds it with meson, newer than the
# build machine's, so these rules do what its meson.build does for x86-64:
#
#   - the C sources of src/meson.build (DAV1D_C);
#   - the bit-depth templates (DAV1D_TMPL), compiled twice, with
#     BITDEPTH=8 and BITDEPTH=16 (8-bit and 10/12-bit video);
#   - the x86 assembly (DAV1D_ASM: SSE, AVX2, AVX-512; dav1d picks at run
#     time what the processor has) through NASM 3.02 (mk/nasm.mk);
#   - meson's configuration, written by hand in lib/dav1d (config.h,
#     config.asm, vcs_version.h), and its flags (DAV1D_FLAGS): C99,
#     -O3 -ffast-math, only the DAV1D_API functions exported.
#
# The same rules, with the build machine's compiler and headers, make a
# Linux libdav1d.a (`make dav1d-host`, run by `make media-samples`): the
# FFmpeg that makes the test references decodes AV1 with the same code.
# FFmpeg's configure finds either through a dav1d.pc (pkg-config).

DAV1D_DIR     := $(THIRD_PARTY)/dav1d
DAV1D_VERSION := 1.5.5

DAV1D_C    := cdf cpu ctx data decode dequant_tables getbits intra_edge itx_1d lf_mask \
              lib log mem msac obu pal picture qm ref refmvs scan tables thread_task \
              warpmv wedge x86/cpu
DAV1D_TMPL := cdef_apply cdef fg_apply filmgrain ipred_prepare ipred itx lf_apply loopfilter \
              looprestoration lr_apply mc recon
DAV1D_ASM  := cpuid lf_mask msac pal refmvs itx_avx512 cdef_avx2 cdef_avx512 itx_avx2 \
              cdef_sse itx_sse \
              filmgrain_avx512 ipred_avx512 loopfilter_avx512 looprestoration_avx512 \
              mc_avx512 filmgrain_avx2 ipred_avx2 loopfilter_avx2 looprestoration_avx2 \
              mc_avx2 filmgrain_sse ipred_sse loopfilter_sse looprestoration_sse mc_sse \
              cdef16_avx512 filmgrain16_avx512 ipred16_avx512 itx16_avx512 \
              loopfilter16_avx512 looprestoration16_avx512 mc16_avx512 cdef16_avx2 \
              filmgrain16_avx2 ipred16_avx2 itx16_avx2 loopfilter16_avx2 \
              looprestoration16_avx2 mc16_avx2 cdef16_sse filmgrain16_sse ipred16_sse \
              itx16_sse loopfilter16_sse looprestoration16_sse mc16_sse

# First on the command line, so dav1d's config.h is the one found.
DAV1D_INC   := -Ilib/dav1d -I$(DAV1D_DIR) -I$(DAV1D_DIR)/include/dav1d -I$(DAV1D_DIR)/include
DAV1D_FLAGS := -std=c99 -D_GNU_SOURCE -O3 -DNDEBUG -fomit-frame-pointer -ffast-math \
               -fvisibility=hidden -Wundef -Werror=vla -Wno-maybe-uninitialized \
               -Wno-missing-field-initializers -Wno-unused-parameter -Wstrict-prototypes \
               -Werror=missing-prototypes
DAV1D_NASMFLAGS := -f elf64 -I$(DAV1D_DIR)/src/ -Ilib/dav1d/
DAV1D_CONFIG := lib/dav1d/config.h lib/dav1d/config.asm lib/dav1d/vcs_version.h mk/dav1d.mk

# The objects of one build, in the directory $(1).
dav1d_objs = $(DAV1D_C:%=$(1)/%.o) $(foreach b,8 16,$(DAV1D_TMPL:%=$(1)/$(b)/%_tmpl.o)) \
             $(DAV1D_ASM:%=$(1)/x86/%.asm.o)

# The rules of one build: objects in $(1), C compiled by $(2).
define DAV1D_RULES
$(1)/%.o: $(DAV1D_DIR)/src/%.c $(DAV1D_CONFIG)
	@mkdir -p $$(dir $$@)
	$(2) -c $$< -o $$@
$(1)/8/%.o: $(DAV1D_DIR)/src/%.c $(DAV1D_CONFIG)
	@mkdir -p $$(dir $$@)
	$(2) -DBITDEPTH=8 -c $$< -o $$@
$(1)/16/%.o: $(DAV1D_DIR)/src/%.c $(DAV1D_CONFIG)
	@mkdir -p $$(dir $$@)
	$(2) -DBITDEPTH=16 -c $$< -o $$@
$(1)/x86/%.asm.o: $(DAV1D_DIR)/src/x86/%.asm $(DAV1D_CONFIG) $(NASM_BIN)
	@mkdir -p $$(dir $$@)
	$(NASM_BIN) $(DAV1D_NASMFLAGS) -MD $$@.d -MQ $$@ $$< -o $$@
endef

# For LeptOS: position-independent, into libdav1d.so.
DAV1D_OBJDIR := $(BUILD_DIR)/app/lib/dav1d
DAV1D_LIB    := $(BUILD_DIR)/app/lib/libdav1d.a
$(eval $(call DAV1D_RULES,$(DAV1D_OBJDIR),$(CC) $(DAV1D_INC) $(APP_CFLAGS) -fPIC $(DAV1D_FLAGS)))
$(DAV1D_LIB): $(call dav1d_objs,$(DAV1D_OBJDIR))
	$(AR) rcs $@.new $^
	mv $@.new $@

# For the build machine (Linux): a static archive.
DAV1D_HOST_DIR := $(BUILD_DIR)/host/dav1d
DAV1D_HOST_LIB := $(DAV1D_HOST_DIR)/libdav1d.a
$(eval $(call DAV1D_RULES,$(DAV1D_HOST_DIR)/obj,gcc -m64 -MMD -MP -Wall -Wextra $(DAV1D_INC) $(DAV1D_FLAGS)))
$(DAV1D_HOST_LIB): $(call dav1d_objs,$(DAV1D_HOST_DIR)/obj)
	ar rcs $@.new $^
	mv $@.new $@

# What pkg-config tells FFmpeg's configure: the headers (third_party/dav1d/
# include, as installed) and how to link. LeptOS's FFmpeg links
# libdav1d.so; the Linux one the archive, which needs threads and libm.
DAV1D_PC      := $(BUILD_DIR)/pkgconfig/dav1d.pc
DAV1D_HOST_PC := $(DAV1D_HOST_DIR)/pc/dav1d.pc
dav1d_pc = printf '%s\n' 'Name: dav1d' 'Description: AV1 decoder (third_party/dav1d)' \
               'Version: $(DAV1D_VERSION)' 'Cflags: -I$(abspath $(DAV1D_DIR)/include)' \
               'Libs: -L$(abspath $(1)) -ldav1d$(2)' > $@
$(DAV1D_PC): mk/dav1d.mk
	@mkdir -p $(dir $@)
	$(call dav1d_pc,$(BUILD_DIR))
$(DAV1D_HOST_PC): mk/dav1d.mk
	@mkdir -p $(dir $@)
	$(call dav1d_pc,$(DAV1D_HOST_DIR), -lpthread -lm)

.PHONY: dav1d-host
dav1d-host: $(DAV1D_HOST_LIB) $(DAV1D_HOST_PC)
