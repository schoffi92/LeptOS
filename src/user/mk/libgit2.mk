# src/user/mk/libgit2.mk (included by src/user/Makefile).
#
# libgit2: git's object store, index, diff, merge and network protocol, as
# a library (unmodified upstream, with xdiff, llhttp and PCRE2 from its
# deps/). Configured by lib/libgit2/git2_features.h (CMake writes that file
# upstream); zlib is miniz. Only its public include/ is seen by programs.
LIBGIT2_DIR  := $(THIRD_PARTY)/libgit2
LIBGIT2_LIB  := $(BUILD_DIR)/app/lib/libgit2.a
LIBGIT2_PCRE := $(addprefix $(LIBGIT2_DIR)/deps/pcre2/pcre2_,auto_possess.c chartables.c \
                  chkdint.c compile.c compile_cgroup.c compile_class.c config.c context.c \
                  convert.c dfa_match.c error.c extuni.c find_bracket.c maketables.c match.c \
                  match_data.c match_next.c newline.c ord2utf.c pattern_info.c script_run.c \
                  serialize.c string_utils.c study.c substitute.c substring.c tables.c ucd.c \
                  valid_utf.c xclass.c)
LIBGIT2_SRCS := $(wildcard $(addprefix $(LIBGIT2_DIR)/src/libgit2/,*.c streams/*.c transports/*.c)) \
                $(wildcard $(LIBGIT2_DIR)/src/util/*.c $(LIBGIT2_DIR)/src/util/hash/sha1dc/*.c \
                           $(LIBGIT2_DIR)/src/util/hash/rfc6234/*.c) \
                $(addprefix $(LIBGIT2_DIR)/src/util/,unix/map.c unix/realpath.c \
                  allocators/stdalloc.c allocators/failalloc.c allocators/debugalloc.c \
                  hash/builtin.c hash/collisiondetect.c) \
                $(wildcard $(LIBGIT2_DIR)/deps/llhttp/*.c $(LIBGIT2_DIR)/deps/xdiff/*.c) \
                $(filter $(wildcard $(LIBGIT2_DIR)/deps/pcre2/*.c),$(LIBGIT2_PCRE))
LIBGIT2_OBJS := $(patsubst $(LIBGIT2_DIR)/%.c,$(BUILD_DIR)/app/lib/libgit2/%.o,$(LIBGIT2_SRCS))
LIBGIT2_CFLAGS := -Ilib/libgit2 $(addprefix -I$(LIBGIT2_DIR)/,src/libgit2 src/util deps/llhttp \
                    deps/xdiff deps/pcre2) \
                  -DSHA1DC_NO_STANDARD_INCLUDES=1 -D'SHA1DC_CUSTOM_INCLUDE_SHA1_C="git2_util.h"' \
                  -D'SHA1DC_CUSTOM_INCLUDE_UBC_CHECK_C="git2_util.h"' \
                  -DHAVE_CONFIG_H -DPCRE2_CODE_UNIT_WIDTH=8 -DPCRE2_STATIC \
                  -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers \
                  -Wno-implicit-fallthrough -Wno-unused-function
LIBGIT2_PCRE_CFLAGS := -Ilib/libgit2/pcre2

# PCRE2's own config.h is in lib/libgit2/pcre2: first in the path for its
# files only (Doom has a config.h too).
$(BUILD_DIR)/app/lib/libgit2/%.o: $(LIBGIT2_DIR)/%.c Makefile mk/libgit2.mk lib/libgit2/git2_features.h
	@mkdir -p $(dir $@)
	$(CC) $(if $(findstring /pcre2/,$<),$(LIBGIT2_PCRE_CFLAGS)) $(APP_CFLAGS) $(LIBGIT2_CFLAGS) -c $< -o $@

$(LIBGIT2_LIB): $(LIBGIT2_OBJS)
	$(AR) rcs $@ $^
