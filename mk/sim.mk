# mk/sim.mk - the LeptOS simulator: LeptOS's own programs, built for this
# machine, on a host kernel (src/sim; the developer's guide is the devkit's
# docs/simulator.md, and mk/devkit.mk puts the simulator in the devkit).
#
#   make sim         simkernel, libratsim, the simulator's programs and its
#                    root (the file system, a folder: $(SIM_DIR)/root)
#   make sim-check   its tests (simtest runs as pid 1 under simkernel)
#
# Programs are built with RAT_SIM: rat.h then sends system calls to
# libratsim (src/sim/ratsim.c), which asks simkernel.
#
# SIM_HOST=linux (the default) builds with the host's gcc; SIM_HOST=windows
# with MinGW-w64 (x86_64-w64-mingw32-gcc): Windows programs (simkernel.exe;
# the ones it starts keep LeptOS's names), SDL 2 built from third_party/SDL2
# and linked in. What differs between the hosts: simhost.h's
# (src/sim/simhost_posix.c, src/sim/simhost_win32.c), the POSIX headers
# LeptOS's programs see (src/sim/posix/win), and simfs's file calls
# (src/sim/fs/simfs_win32.c).

SIM_HOST   ?= linux
SIM_DIR    := $(BUILD_DIR)/sim/$(SIM_HOST)
ifeq ($(SIM_HOST),windows)
SIM_CC      := x86_64-w64-mingw32-gcc
SIM_AR      := x86_64-w64-mingw32-ar
SIM_OBJCOPY := x86_64-w64-mingw32-objcopy
SIM_NM      := x86_64-w64-mingw32-nm
SIM_X       := .exe
SIM_HOSTSYS := win32
# Every program gets src/sim/utf8.manifest: its arguments, variables and file
# names are UTF-8, whatever Windows's code page (a user called Jose with an
# accent), as simfs and LeptOS's programs have them.
SIM_UTF8_O  := $(SIM_DIR)/utf8.o
SIM_LIBS    := $(SIM_UTF8_O) -static -pthread -Wl,--gc-sections -lws2_32 -lsynchronization -lbcrypt
else
SIM_CC      ?= $(HOSTCC)
SIM_AR      := ar
SIM_OBJCOPY := objcopy
SIM_NM      := nm
SIM_X       :=
SIM_HOSTSYS := posix
# As LeptOS links its programs: what nothing calls is left out (the
# dialogs must fit gfx.c's 192 KiB buffer).
SIM_LIBS    := -pthread -lrt -Wl,--gc-sections
SIM_DL      := -ldl
endif
SIM_PX     := $(SIM_DIR)/px
SIM_PX_SRC  := syscalls posix dirent popen pwd utsname socket lxstdio
# On Windows the layer also brings what MinGW's C library has not, or has
# otherwise, as LeptOS's newlib has it: signal(), raise() and setenv()
# (lxwin.c), and newlib's glob, fnmatch, regex and getopt (MinGW's stops
# at the first operand: "unzip a.zip -d dir" would not see -d).
SIM_NL_POSIX := third_party/newlib/newlib/libc/posix
SIM_NL_SRC  := glob fnmatch regcomp regexec regerror regfree collate collcmp
SIM_NL_STDLIB := third_party/newlib/newlib/libc/stdlib
ifeq ($(SIM_HOST),windows)
SIM_PX_SRC  += lxwin $(SIM_NL_SRC) getopt
endif
SIM_PX_RAW  := $(SIM_PX_SRC:%=$(SIM_PX)/raw/%.o)
SIM_PX_OBJS := $(SIM_PX_SRC:%=$(SIM_PX)/%.o) $(SIM_PX)/simlx.o
SIM_PX_LIB  := $(SIM_DIR)/libsimpx.a
# The layer and what is built on it see src/sim/posix/include first: its
# stdio.h (lxstdio.c's) instead of the host's. On Windows, then
# src/sim/posix/win: the POSIX headers, with MinGW's own names left out
# (NO_OLDNAMES), so open() and struct stat are LeptOS's.
SIM_PX_INC  := -Isrc/sim/posix/include
ifeq ($(SIM_HOST),windows)
SIM_PX_INC  += -Isrc/sim/posix/win -DNO_OLDNAMES
# GCC's own printf family on MinGW is checked as the C runtime's (no %llu,
# %zu): without it, as the declarations (gnu_printf) say.
SIM_PX_INC  += -fno-builtin-printf -fno-builtin-fprintf -fno-builtin-vprintf \
               -fno-builtin-vfprintf -fno-builtin-puts -fno-builtin-putchar \
               -fno-builtin-fputs -fno-builtin-fputc -fno-builtin-fwrite
endif
SIM_PX_CFLAGS = $(SIM_CFLAGS) $(SIM_PX_INC) -D__NO_INLINE__ -U_FORTIFY_SOURCE \
                -D_FORTIFY_SOURCE=0
# simlx.c calls the layer by its new names; on Linux it is built on the
# host's headers (its glob is the host's), on Windows on the layer's.
ifeq ($(SIM_HOST),windows)
SIM_SIMLX_CFLAGS = $(SIM_PX_CFLAGS)
else
SIM_SIMLX_CFLAGS = $(SIM_CFLAGS)
endif
# What simlx.c defines for the layer (mkstemp on LeptOS's open, glob on
# LeptOS's folders): renamed like the layer's own.
SIM_PX_STDIO := mkstemp mkostemp glob

# Each function in a section of its own, and each variable (on Windows,
# MinGW's gcc would put a zeroed one's section in the file: not there).
ifeq ($(SIM_HOST),windows)
SIM_SECTIONS := -ffunction-sections
else
SIM_SECTIONS := -ffunction-sections -fdata-sections
endif
SIM_CFLAGS := -std=gnu11 -O2 -g -Wall -Wextra -DRAT_SIM -Isrc/include -Isrc/user/lib -Isrc/sim \
              $(SIM_SECTIONS)
# Windows: Windows 10's API (AF_UNIX, WaitOnAddress), and C99's printf
# (MinGW's, so %llu and %zu mean what they do on Linux). A dialog carries
# the C runtime (linked in): gfx.c reads one into a bigger buffer. On
# either host formdlg carries MGF too (no shared libraries here).
ifeq ($(SIM_HOST),windows)
SIM_CFLAGS += -D_WIN32_WINNT=0x0A00 -D__USE_MINGW_ANSI_STDIO=1 -DGFX_DLG_IMAGE_MAX='(2048 * 1024)'
else
SIM_CFLAGS += -DGFX_DLG_IMAGE_MAX='(1024 * 1024)'
endif
# Windows is LLP64: long is 32 bits. LeptOS's own rat_printf("%ld") of an
# int64_t (terminal, packfs: exit codes, errors) is right on LeptOS and
# reads the low half here, which is the same for such small numbers; its
# format check is left out rather than its translated messages changed.
# libvorbis has alloca in malloc.h there.
# MinGW's gcc names a program without an extension NAME.exe; the
# programs the simulator's kernel starts (bin/, the root's /bin) keep
# LeptOS's names: each link ends with SIM_EXE_FIX.
ifeq ($(SIM_HOST),windows)
SIM_EXE_FIX = && mv -f $@.exe $@
SIM_STRIP := x86_64-w64-mingw32-strip
else
SIM_EXE_FIX =
SIM_STRIP := strip
endif
ifeq ($(SIM_HOST),windows)
SIM_LLP64 := -Wno-format
SIM_NO_VISIBILITY := -Wno-attributes
SIM_ALLOCA :=
else
SIM_LLP64 :=
SIM_NO_VISIBILITY :=
SIM_ALLOCA := -DHAVE_ALLOCA_H
endif
SIM_HDRS   := src/sim/simproto.h src/include/rat/abi.h src/user/lib/rat.h

# Third-party code the simulator's programs use, built for the host from
# the same unmodified sources as LeptOS's (src/user/mk/*.mk), without
# warnings (their LeptOS builds pick theirs one by one).
SIM_TP       := third_party
SIM_TP_CFLAGS := -std=gnu11 -O2 -g -w $(SIM_SECTIONS)
SIM_TP_OBJ   := $(SIM_DIR)/tp
SIM_ZLIB_OBJS := $(patsubst $(SIM_TP)/%.c,$(SIM_TP_OBJ)/%.o,$(wildcard $(SIM_TP)/zlib/*.c))
SIM_WEBP_OBJS := $(patsubst $(SIM_TP)/%.c,$(SIM_TP_OBJ)/%.o,$(wildcard $(addprefix $(SIM_TP)/libwebp/, \
                   $(addsuffix /*.c,sharpyuv src/dec src/enc src/dsp src/utils src/demux))))
SIM_CJSON_OBJ := $(SIM_TP_OBJ)/cJSON/cJSON.o
SIM_MINIZ_OBJ := $(SIM_TP_OBJ)/miniz/miniz.o
# Ogg Vorbis (src/user/mk/ogg.mk: libvorbis_la_SOURCES, and vorbisfile),
# for libaudiodec.
SIM_OGG_CFLAGS := -Isrc/user/lib/ogg -I$(SIM_TP)/libogg/include -I$(SIM_TP)/libvorbis/include
SIM_OGG_OBJS  := $(addprefix $(SIM_TP_OBJ)/libogg/src/,bitwise.o framing.o) \
                 $(addprefix $(SIM_TP_OBJ)/libvorbis/lib/,$(addsuffix .o,mdct smallft block envelope \
                   window lsp lpc analysis synthesis psy info floor1 floor0 res0 mapping0 registry \
                   codebook sharedbook lookup bitrate vorbisfile))
SIM_LUA_OBJS  := $(patsubst $(SIM_TP)/%.c,$(SIM_TP_OBJ)/%.o, \
                   $(filter-out $(SIM_TP)/lua/lua.c,$(wildcard $(SIM_TP)/lua/*.c)))

$(SIM_TP_OBJ)/zlib/%.o: $(SIM_TP)/zlib/%.c mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_TP_CFLAGS) -DHAVE_UNISTD_H -DHAVE_STDARG_H -c -o $@ $<
$(SIM_TP_OBJ)/libwebp/%.o: $(SIM_TP)/libwebp/%.c mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_TP_CFLAGS) -I$(SIM_TP)/libwebp -I$(SIM_TP)/libwebp/src -c -o $@ $<
$(SIM_TP_OBJ)/libogg/%.o: $(SIM_TP)/libogg/%.c mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_TP_CFLAGS) $(SIM_OGG_CFLAGS) -c -o $@ $<
$(SIM_TP_OBJ)/libvorbis/%.o: $(SIM_TP)/libvorbis/%.c mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_TP_CFLAGS) $(SIM_OGG_CFLAGS) -I$(SIM_TP)/libvorbis/lib $(SIM_ALLOCA) -c -o $@ $<
$(SIM_CJSON_OBJ): $(SIM_TP)/cJSON/cJSON.c mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_TP_CFLAGS) -c -o $@ $<
$(SIM_MINIZ_OBJ): $(SIM_TP)/miniz/miniz.c mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_TP_CFLAGS) -DMINIZ_NO_STDIO -DMINIZ_NO_TIME -DMINIZ_NO_ARCHIVE_WRITING_APIS -c -o $@ $<

# LeptOS's programs (Lua, the shell and its tools, display, the dialogs...)
# are built on LeptOS's whole POSIX layer (below): their files, users,
# pipes and terminals are LeptOS's. The simulator's own parts that work on
# the PC (siminit, simfs, simscreen, simsound, the test drivers) are not.
SIM_PX_HDRS  := src/sim/posix/include/stdio.h src/sim/posix/include/spawn.h src/sim/posix/lxhost.h
ifeq ($(SIM_HOST),windows)
SIM_PX_HDRS  += $(shell find src/sim/posix/win -name '*.h')
endif

# Lua as LeptOS builds it (src/user/mk/lua.mk: its search path, luaposix.h),
# on LeptOS's POSIX layer like the tools: compiled, then renamed, so its
# io.popen and os.execute are LeptOS's, through LeptOS's sh.
SIM_LUA_CFLAGS := $(SIM_PX_INC) -D'LUA_PATH_DEFAULT="/lib/lua/?.lua;/lib/lua/?/init.lua;./?.lua;./?/init.lua"' \
                  -D'LUA_CPATH_DEFAULT="/lib/lua/?.so"' -D'LUA_DIRSEP="/"' -include src/user/apps/lua/luaposix.h \
                  -D__NO_INLINE__ -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0
$(SIM_TP_OBJ)/luaraw/%.o: $(SIM_TP)/lua/%.c src/user/apps/lua/luaposix.h mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_TP_CFLAGS) $(SIM_LUA_CFLAGS) -c -o $@ $<
# C modules: LeptOS's search path, through a dlopen of the simulator's own
# (src/sim/lua/simdl.c).
$(SIM_TP_OBJ)/luaraw/loadlib.o: SIM_LUA_CFLAGS += -DLUA_USE_DLOPEN -Ddlopen=simdl_open \
    -Ddlsym=simdl_sym -Ddlerror=simdl_error -Ddlclose=simdl_close
$(SIM_TP_OBJ)/lua/%.o: $(SIM_TP_OBJ)/luaraw/%.o $(SIM_PX)/rename.txt
	@mkdir -p $(dir $@)
	$(SIM_OBJCOPY) --redefine-syms=$(SIM_PX)/rename.txt $< $@

# LeptOS's lib/ for the host: what native programs link, with ttf.c
# (stb_truetype), image.c (stb_image, libwebp, zlib) and audiodec.c
# (dr_mp3, dr_flac, Ogg Vorbis). Not: rat.c (libratsim has its parts),
# tls_get_addr.c (LeptOS's TLS), and what needs libraries the simulator
# does not build yet: TLS and signatures. Built twice:
#   libleptos.a       for LeptOS's programs: on the POSIX layer, renamed
#                     like them (its third-party objects too, renamed)
#   libleptos-host.a  for the simulator's own parts, on the PC's files
SIM_LIB_SKIP := rat tls_get_addr tls age minisig sshsig rootrun disks
SIM_LIB_SRC  := $(filter-out $(SIM_LIB_SKIP:%=src/user/lib/%.c),$(wildcard src/user/lib/*.c))
SIM_LIB_TP   := $(SIM_ZLIB_OBJS) $(SIM_WEBP_OBJS) $(SIM_OGG_OBJS)
SIM_LIB_OBJS := $(SIM_LIB_SRC:src/user/lib/%.c=$(SIM_DIR)/lib/%.o) \
                $(SIM_LIB_TP:$(SIM_TP_OBJ)/%=$(SIM_DIR)/lxtp/%)
SIM_LEPTOS   := $(SIM_DIR)/libleptos.a
# On Windows the host flavour leaves out what is about LeptOS's terminals,
# users and network (MinGW has no POSIX for them; nothing host-side uses
# them).
ifeq ($(SIM_HOST),windows)
SIM_HLIB_SKIP := termline pty_client theme uitheme httpc
endif
SIM_HLIB_SRC := $(filter-out $(SIM_HLIB_SKIP:%=src/user/lib/%.c),$(SIM_LIB_SRC))
SIM_HLIB_OBJS := $(SIM_HLIB_SRC:src/user/lib/%.c=$(SIM_DIR)/hlib/%.o) $(SIM_LIB_TP)
SIM_LEPTOS_HOST := $(SIM_DIR)/libleptos-host.a

# SDL 2 for simscreen and simsound: the system's (libsdl2-dev) on Linux;
# on Windows, built here from third_party/SDL2: SDL's generic core and its
# Windows backends, with src/sim/sdl/SDL_config.h (SDL's Windows
# configuration, less joysticks, haptics, sensors, GPU renderers and
# OpenGL). As LeptOS's build (src/user/mk/sdl2.mk), the headers and the
# configuration are copied into one folder. The Direct3D renderers are
# off, but their sources are built: on Windows they always define the
# SDL_RenderGetD3D*Device functions SDL's dynamic API names.
ifeq ($(SIM_HOST),windows)
SIM_SDL_DIR  := $(SIM_TP)/SDL2
SIM_SDL_INC  := $(SIM_DIR)/sdl2/include
SIM_SDL_LIB  := $(SIM_DIR)/libSDL2.a
SIM_SDL_DEP  := $(SIM_SDL_LIB)
SIM_SDL_SUBDIRS := atomic audio audio/directsound audio/disk audio/dummy audio/winmm core/windows \
                   cpuinfo dynapi events file filesystem/windows haptic haptic/dummy hidapi joystick \
                   joystick/dummy libm loadso/windows locale locale/windows misc misc/windows power \
                   render render/direct3d render/direct3d11 render/direct3d12 render/software sensor sensor/dummy stdlib thread thread/windows timer \
                   timer/windows video video/dummy video/windows video/yuv2rgb
# Of the generic threads, what SDL_config_windows.h asks for (the
# condition variable fallback).
SIM_SDL_SRC  := $(wildcard $(SIM_SDL_DIR)/src/*.c) \
                $(foreach d,$(SIM_SDL_SUBDIRS),$(wildcard $(SIM_SDL_DIR)/src/$(d)/*.c)) \
                $(SIM_SDL_DIR)/src/thread/generic/SDL_syscond.c
SIM_SDL_OBJS := $(patsubst $(SIM_SDL_DIR)/src/%.c,$(SIM_DIR)/sdl2/src/%.o,$(SIM_SDL_SRC))

$(SIM_SDL_INC)/.stamp: $(wildcard $(SIM_SDL_DIR)/include/*.h) src/sim/sdl/SDL_config.h mk/sim.mk
	@rm -rf $(SIM_SDL_INC)
	@mkdir -p $(SIM_SDL_INC)
	cp $(SIM_SDL_DIR)/include/*.h $(SIM_SDL_INC)/
	cp src/sim/sdl/SDL_config.h $(SIM_SDL_INC)/SDL_config.h
	@touch $@

$(SIM_DIR)/sdl2/src/%.o: $(SIM_SDL_DIR)/src/%.c $(SIM_SDL_INC)/.stamp mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_TP_CFLAGS) -I$(SIM_SDL_INC) -I$(SIM_SDL_DIR)/src -c -o $@ $<

$(SIM_SDL_LIB): $(SIM_SDL_OBJS)
	rm -f $@
	$(SIM_AR) rcs $@ $^

SIM_SDL_CFLAGS = -I$(SIM_SDL_INC) -DSDL_MAIN_HANDLED
SIM_SDL_LIBS   = $(SIM_SDL_LIB) -lsetupapi -lwinmm -limm32 -lversion -lole32 -loleaut32 \
                 -lgdi32 -luser32 -lshell32 -ladvapi32 -lcfgmgr32 -luuid -ldxguid
else
SIM_SDL_CFLAGS := $(shell sdl2-config --cflags 2>/dev/null)
SIM_SDL_LIBS   := $(shell sdl2-config --libs 2>/dev/null)
endif

# The simulated machine's programs: simulator parts and LeptOS's own.
SIM_BIN      := $(SIM_DIR)/bin
SIM_ROOT     := $(SIM_DIR)/root
# LeptOS's shell and coreutils, for io.popen and os.execute (built below).
SIM_TOOLS := sh basename cat chmod chown clear cmp cp cut date df diff dirname du echo env false \
             find grep gzip head id kill ln ls mkdir mv nl printf ps rm rmdir sed seq sleep sort \
             stat tail tar tee timezone touch tr true uname uniq unzip wc which whoami xargs zip
SIM_PROGRAMS := $(SIM_BIN)/siminit $(SIM_BIN)/simscreen $(SIM_BIN)/inputd $(SIM_BIN)/display \
                $(SIM_BIN)/simfs $(SIM_BIN)/mountd $(SIM_BIN)/packfs $(SIM_BIN)/lua \
                $(SIM_BIN)/audiod $(SIM_BIN)/simsound $(SIM_TOOLS:%=$(SIM_BIN)/%) \
                $(SIM_BIN)/clipd $(SIM_BIN)/ptyd $(SIM_BIN)/terminal $(SIM_DIALOGS:%=$(SIM_BIN)/%) \
                $(SIM_BIN)/simgfx $(SIM_BIN)/simfstest $(SIM_BIN)/simcalc $(SIM_BIN)/simdriver \
                $(SIM_BIN)/notifyd
# What LeptOS programs find in /bin (gfx.c's dialogs, terminal.c's
# program): those of the simulator's that are, stripped, in the root's bin/.
SIM_DIALOGS  := msgbox filedlg inputbox props formdlg fontbake
SIM_ROOT_BIN := $(addprefix $(SIM_ROOT)/bin/,lua terminal $(SIM_DIALOGS) $(SIM_TOOLS))

SIMKERNEL  := $(SIM_DIR)/simkernel$(SIM_X)
SIM_LIBRAT := $(SIM_DIR)/libratsim.a
SIMTEST    := $(SIM_DIR)/simtest$(SIM_X)

.PHONY: sim sim-check

sim: $(SIMKERNEL) $(SIM_LIBRAT) $(SIMTEST) $(SIM_PROGRAMS) $(SIM_ROOT)/.stamp $(SIM_ROOT_BIN)

# What differs between the hosts (simhost.h): simkernel and libratsim
# both link it.
SIM_HOST_O  := $(SIM_DIR)/simhost_$(SIM_HOSTSYS).o

$(SIM_UTF8_O): src/sim/utf8.manifest mk/sim.mk
	@mkdir -p $(dir $@)
	echo '1 24 "$<"' | x86_64-w64-mingw32-windres -O coff -o $@

# (Every program links it, so the manifest, where there is one, is made first.)
$(SIM_HOST_O): src/sim/simhost_$(SIM_HOSTSYS).c src/sim/simhost.h mk/sim.mk | $(SIM_UTF8_O)
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_CFLAGS) -c -o $@ $<

$(SIMKERNEL): src/sim/simkernel.c $(SIM_HOST_O) src/sim/simhost.h $(SIM_HDRS) mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_CFLAGS) -o $@ $< $(SIM_HOST_O) $(SIM_LIBS)

$(SIM_DIR)/ratsim.o: src/sim/ratsim.c src/sim/simhost.h $(SIM_HDRS) mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_CFLAGS) -c -o $@ $<

$(SIM_LIBRAT): $(SIM_DIR)/ratsim.o $(SIM_HOST_O)
	rm -f $@
	$(SIM_AR) rcs $@ $^

$(SIMTEST): src/sim/test/simtest.c $(SIM_LIBRAT) $(SIM_HDRS)
	$(SIM_CC) $(SIM_CFLAGS) -o $@ $< $(SIM_LIBRAT) $(SIM_LIBS)

SIM_LIB_INC = -I$(SIM_TP)/stb -I$(SIM_TP)/zlib -I$(SIM_TP)/libwebp/src $(SIM_OGG_CFLAGS) \
              -I$(SIM_TP)/dr_libs
# libleptos.a: on LeptOS's POSIX layer, renamed.
$(SIM_DIR)/lib/raw/%.o: src/user/lib/%.c $(SIM_HDRS) $(SIM_PX_HDRS) mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_OS_CFLAGS) $(SIM_LIB_INC) -c -o $@ $<
$(SIM_DIR)/lib/%.o: $(SIM_DIR)/lib/raw/%.o $(SIM_PX)/rename.txt
	$(SIM_OBJCOPY) --redefine-syms=$(SIM_PX)/rename.txt $< $@
$(SIM_DIR)/lxtp/%.o: $(SIM_TP_OBJ)/%.o $(SIM_PX)/rename.txt
	@mkdir -p $(dir $@)
	$(SIM_OBJCOPY) --redefine-syms=$(SIM_PX)/rename.txt $< $@
# libleptos-host.a: the PC's C library.
$(SIM_DIR)/hlib/%.o: src/user/lib/%.c $(SIM_HDRS) mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_CFLAGS) $(SIM_LIB_INC) -c -o $@ $<
# dr_mp3 and dr_flac, compiled in: as LeptOS's build, their unused variables.
$(SIM_DIR)/lib/raw/audiodec.o $(SIM_DIR)/hlib/audiodec.o: SIM_CFLAGS += -Wno-unused-variable
# Windows: intl.c's symbol visibility (ELF's) means nothing to a .exe.
$(SIM_DIR)/lib/raw/intl.o $(SIM_DIR)/hlib/intl.o: SIM_CFLAGS += $(SIM_NO_VISIBILITY)

$(SIM_LEPTOS): $(SIM_LIB_OBJS)
	rm -f $@
	$(SIM_AR) rcs $@ $^
$(SIM_LEPTOS_HOST): $(SIM_HLIB_OBJS)
	rm -f $@
	$(SIM_AR) rcs $@ $^

# One of the simulator's own programs: its sources, then libleptos-host
# and libratsim.
SIM_LINK = $(SIM_CC) $(SIM_CFLAGS) -o $@ $(filter %.c,$^) $(SIM_LEPTOS_HOST) $(SIM_LIBRAT) \
           $(SIM_LIBS) -lm

# One of LeptOS's programs: its sources compiled on LeptOS's POSIX layer
# (src/sim/posix/include, lxhost.h), renamed as the layer is, then linked
# as the tools are: simlx.o by name (its start), the layer, libleptos,
# libratsim. sim_os_prog: the name, the sources, more flags.
SIM_OS_CFLAGS = $(SIM_PX_CFLAGS) -include src/sim/posix/lxhost.h
define sim_os_obj
$$(SIM_DIR)/os/$(1)/raw/$$(basename $$(notdir $(2))).o: $(2) $$(SIM_HDRS) $$(SIM_PX_HDRS) mk/sim.mk
	@mkdir -p $$(dir $$@)
	$$(SIM_CC) $$(SIM_OS_CFLAGS) $(3) -c -o $$@ $$<
$$(SIM_DIR)/os/$(1)/$$(basename $$(notdir $(2))).o: $$(SIM_DIR)/os/$(1)/raw/$$(basename $$(notdir $(2))).o \
                                                    $$(SIM_PX)/rename.txt
	$$(SIM_OBJCOPY) --redefine-syms=$$(SIM_PX)/rename.txt $$< $$@
endef
define sim_os_prog
SIM_OS_OBJS_$(1) := $$(foreach s,$(2),$$(SIM_DIR)/os/$(1)/$$(basename $$(notdir $$(s))).o)
$$(foreach s,$(2),$$(eval $$(call sim_os_obj,$(1),$$(s),$(3))))
$$(SIM_BIN)/$(1): $$(SIM_OS_OBJS_$(1)) $$(SIM_PX)/simlx.o $$(SIM_PX_LIB) $$(SIM_LEPTOS) $$(SIM_LIBRAT)
	@mkdir -p $$(dir $$@)
	$$(SIM_CC) $$(SIM_CFLAGS) -o $$@ $$(SIM_OS_OBJS_$(1)) $$(SIM_PX)/simlx.o $$(SIM_PX_LIB) \
	    $$(SIM_LEPTOS) $$(SIM_LIBRAT) $$(SIM_LIBS) -lm $$(SIM_EXE_FIX)
endef

$(SIM_BIN)/siminit: src/sim/init/siminit.c $(SIM_CJSON_OBJ) $(SIM_LEPTOS_HOST) $(SIM_LIBRAT) $(SIM_HDRS)
	@mkdir -p $(dir $@)
	$(SIM_LINK) -I$(SIM_TP)/cJSON $(SIM_CJSON_OBJ) $(SIM_EXE_FIX)

$(SIM_BIN)/simscreen: src/sim/screen/simscreen.c src/user/lib/clip.c src/sim/simscreen.h src/sim/simpng.h \
                             $(SIM_LIBRAT) $(SIM_SDL_DEP) $(SIM_HDRS)
	@mkdir -p $(dir $@)
	@test -n "$(SIM_SDL_LIBS)" || { echo "simscreen needs SDL 2: apt install libsdl2-dev"; exit 1; }
	$(SIM_CC) $(SIM_CFLAGS) $(SIM_SDL_CFLAGS) -o $@ $(filter %.c,$^) $(SIM_LIBRAT) $(SIM_SDL_LIBS) $(SIM_LIBS) \
	    $(SIM_EXE_FIX)

# LeptOS's display server on the simulator's backend (gpu_sim.c instead
# of gpu.c and the hardware backends), and its input service: unchanged.
# Native programs' main takes (uint64_t, uint64_t), not (argc, argv).
$(eval $(call sim_os_prog,display,src/user/programs/display/display.c src/user/lib/eventq.c src/sim/display/gpu_sim.c,\
    -Isrc/user/programs/display -Wno-main))
$(SIM_DIR)/os/display/raw/display.o $(SIM_DIR)/os/display/raw/gpu_sim.o: \
    src/user/programs/display/gpu.h src/sim/simscreen.h
$(eval $(call sim_os_prog,inputd,src/user/programs/inputd/inputd.c src/user/programs/inputd/pads.c,-Wno-main))

# The file system: simfs (the sim root, its dev/ and proc/, app folders),
# and LeptOS's mountd and packfs, unchanged. On Windows simfs works on
# NTFS through src/sim/fs/simfs_win32.c (64-bit file offsets: off_t).
ifeq ($(SIM_HOST),windows)
SIM_SIMFS_SRC := src/sim/fs/simfs_win32.c
SIM_SIMFS_FLAGS := -D_FILE_OFFSET_BITS=64
endif
$(SIM_BIN)/simfs: src/sim/fs/simfs.c $(SIM_SIMFS_SRC) src/sim/fs/simfs_win32.h $(SIM_CJSON_OBJ) \
                  $(SIM_LEPTOS_HOST) $(SIM_LIBRAT)
	@mkdir -p $(dir $@)
	$(SIM_LINK) -I$(SIM_TP)/cJSON $(SIM_SIMFS_FLAGS) $(SIM_CJSON_OBJ) $(SIM_EXE_FIX)
$(eval $(call sim_os_prog,mountd,src/user/programs/mountd/mountd.c,-Wno-main))
$(eval $(call sim_os_prog,packfs,src/user/programs/packfs/packfs.c,-Wno-main $(SIM_LLP64)))

# Sound: LeptOS's audiod, unchanged, and simsound, the driver that plays
# its mix on the PC (SDL audio).
$(eval $(call sim_os_prog,audiod,src/user/programs/audiod/audiod.c src/user/programs/audiod/nodes.c src/user/programs/audiod/mic.c src/user/lib/audiograph.c src/user/lib/audiorule.c src/user/lib/speaker.c src/user/lib/users.c,))
$(SIM_BIN)/simsound: src/sim/sound/simsound.c $(SIM_LIBRAT) $(SIM_SDL_DEP) $(SIM_HDRS)
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_CFLAGS) $(SIM_SDL_CFLAGS) -o $@ $< $(SIM_LIBRAT) $(SIM_SDL_LIBS) $(SIM_LIBS) \
	    $(SIM_EXE_FIX)

# The clipboard (clipd) and the terminal (ptyd, terminal), unchanged; and
# the dialogs (gfx.c starts them from /bin).
$(eval $(call sim_os_prog,clipd,src/user/programs/clipd/clipd.c,))
$(eval $(call sim_os_prog,ptyd,src/user/programs/ptyd/ptyd.c,))
$(eval $(call sim_os_prog,terminal,src/user/programs/terminal/terminal.c,-Wno-main $(SIM_LLP64)))
$(foreach p,msgbox filedlg inputbox props,$(eval $(call sim_os_prog,$(p),src/user/programs/$(p)/$(p).c,)))
# formdlg is an MGF program: MGF's sources go with it (no shared libraries here).
$(eval $(call sim_os_prog,formdlg,src/user/apps/formdlg/formdlg.c $(wildcard src/user/lib/mgf/*.c),\
    -Isrc/user/lib/mgf -I$(SIM_TP)/stb))
$(eval $(call sim_os_prog,fontbake,src/user/apps/fontbake/fontbake.c,-I$(SIM_TP)/stb))
# Notifications (an achievement's toast): notifyd, an MGF program too.
$(eval $(call sim_os_prog,notifyd,src/user/apps/notifyd/notifyd.c $(wildcard src/user/lib/mgf/*.c),\
    -Isrc/user/lib/mgf -I$(SIM_TP)/stb))

# Into the root's /bin, where LeptOS programs look (stripped: gfx.c reads
# a dialog into a 192 KiB buffer).
$(SIM_ROOT)/bin/%: $(SIM_BIN)/% $(SIM_ROOT)/.stamp
	$(SIM_STRIP) -o $@ $<

# /bin/lua: LeptOS's (apps/lua: Lua's own lua.c, our modules), on LeptOS's
# POSIX layer. No network yet: simradio.c stands in for luaradio.c
# (audio.radio, audio.resolve).
SIM_LUA_MODS := main luagfx luasys term luazip luaaudio luaeq luamgf luagame luaapp
# require "mgf", require "game": MGF's and libgame's sources go with it (no
# shared libraries here).
SIM_LUA_MGF_OBJS := $(patsubst src/user/lib/mgf/%.c,$(SIM_DIR)/lua/mgf/%.o,$(wildcard src/user/lib/mgf/*.c))
SIM_LUA_GAME_OBJS := $(patsubst src/user/lib/game/%.c,$(SIM_DIR)/lua/game/%.o,$(wildcard src/user/lib/game/*.c))
SIM_LUA_MOD_OBJS := $(addprefix $(SIM_DIR)/lua/,$(addsuffix .o,$(SIM_LUA_MODS) simradio)) \
                    $(SIM_LUA_MGF_OBJS) $(SIM_LUA_GAME_OBJS)
SIM_LUA_MOD_CFLAGS = $(SIM_PX_CFLAGS) -include src/user/apps/lua/luaposix.h \
    -include src/sim/posix/lxhost.h -I$(SIM_TP)/lua -I$(SIM_TP)/cJSON -I$(SIM_TP)/miniz \
    -Isrc/user/apps/lua -Isrc/user/lib/mgf -Isrc/user/lib/game -DMINIZ_NO_STDIO -DMINIZ_NO_TIME -DMINIZ_NO_ARCHIVE_WRITING_APIS
$(SIM_DIR)/lua/raw/%.o: src/user/apps/lua/%.c src/user/apps/lua/luamods.h src/sim/posix/lxhost.h \
                        $(SIM_HDRS) mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_LUA_MOD_CFLAGS) -c -o $@ $<
$(SIM_DIR)/lua/mgf/raw/%.o: src/user/lib/mgf/%.c $(wildcard src/user/lib/mgf/*.h) $(SIM_HDRS) mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_LUA_MOD_CFLAGS) -Ithird_party/stb -c -o $@ $<
$(SIM_DIR)/lua/mgf/%.o: $(SIM_DIR)/lua/mgf/raw/%.o $(SIM_PX)/rename.txt
	$(SIM_OBJCOPY) --redefine-syms=$(SIM_PX)/rename.txt $< $@
$(SIM_DIR)/lua/game/raw/%.o: src/user/lib/game/%.c src/user/lib/game/lgame.h $(SIM_HDRS) mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_LUA_MOD_CFLAGS) -c -o $@ $<
$(SIM_DIR)/lua/game/%.o: $(SIM_DIR)/lua/game/raw/%.o $(SIM_PX)/rename.txt
	$(SIM_OBJCOPY) --redefine-syms=$(SIM_PX)/rename.txt $< $@
# require "app" and "test": apps/lua/*.lua as C strings (tools/lua2c.sh), as on LeptOS.
$(SIM_DIR)/lua/gen/%_lua.c: src/user/apps/lua/%.lua tools/lua2c.sh
	@mkdir -p $(dir $@)
	sh tools/lua2c.sh $< $*_lua > $@
$(SIM_DIR)/lua/raw/luaapp.o: $(SIM_DIR)/lua/gen/app_lua.c $(SIM_DIR)/lua/gen/test_lua.c
$(SIM_DIR)/lua/raw/luaapp.o: SIM_LUA_MOD_CFLAGS += -I$(SIM_DIR)/lua/gen
$(SIM_DIR)/lua/raw/simradio.o: src/sim/lua/simradio.c mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_LUA_MOD_CFLAGS) -c -o $@ $<
$(SIM_DIR)/lua/%.o: $(SIM_DIR)/lua/raw/%.o $(SIM_PX)/rename.txt
	$(SIM_OBJCOPY) --redefine-syms=$(SIM_PX)/rename.txt $< $@
# What a C module may take from this Lua (cc/exports.txt: name, T function
# or D variable): Lua's API, and the C library of the POSIX layer under its
# new names (not the layer's own posix_ helpers); and the same as a table.
SIM_CC_DIR := $(SIM_DIR)/cc
$(SIM_CC_DIR)/exports.txt: $(SIM_PX_OBJS) $(SIM_LUA_OBJS) mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_NM) -g --defined-only $(SIM_PX_OBJS) $(SIM_LUA_OBJS) | awk 'NF == 3 { print $$3, $$2 }' | \
	    awk '$$2 ~ /^[TW]$$/ && $$1 ~ /^lx_/ && $$1 !~ /^lx_posix_/ || $$1 ~ /^lx_posix_spawn/ && $$2 == "T" || \
	         $$2 == "T" && $$1 ~ /^lua(L|open)?_/ { print $$1, "T" } \
	         $$1 ~ /^lx_std(in|out|err)$$/ { print $$1, "D" }' | LC_ALL=C sort -u > $@.new
	mv $@.new $@
$(SIM_DIR)/lua/gen/simdl_exports.c: $(SIM_CC_DIR)/exports.txt
	@mkdir -p $(dir $@)
	awk 'BEGIN { print "#include \"simdl.h\"" } { print "extern char " $$1 "[];"; t = t "    { \"" $$1 "\", " $$1 " },\n" } \
	     END { printf "const struct simdl_export simdl_exports[] = {\n%s    { 0, 0 }\n};\n", t }' $< > $@
SIM_DL_OBJS := $(SIM_DIR)/lua/simdl.o $(SIM_DIR)/lua/simdl_exports.o
$(SIM_DIR)/lua/simdl.o: src/sim/lua/simdl.c src/sim/lua/simdl.h mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_CFLAGS) -c -o $@ $<
$(SIM_DIR)/lua/simdl_exports.o: $(SIM_DIR)/lua/gen/simdl_exports.c src/sim/lua/simdl.h
	$(SIM_CC) $(SIM_CFLAGS) -Isrc/sim/lua -c -o $@ $<

# simcc, which compiles such modules (src/sim/cc), with what it needs: also
# the devkit's leptos-cc --sim.
$(SIM_CC_DIR)/.stamp: src/sim/cc/simcc src/sim/cc/mkcc.sh $(SIM_CC_DIR)/exports.txt $(SIM_PX)/rename.txt \
                      $(shell find src/sim/posix/include src/sim/posix/win -name '*.h')
	sh src/sim/cc/mkcc.sh $(SIM_CC_DIR) $(SIM_HOST) $(SIM_PX)/rename.txt $(SIM_CC_DIR)/exports.txt
	@touch $@
sim: $(SIM_CC_DIR)/.stamp

# sim-check's app with C modules: the app's folder, whose .so files stand
# for LeptOS's, and the modules (src/sim/test/luacmod/main.lua says which).
SIM_CMTEST := $(SIM_DIR)/cmtest
$(SIM_CMTEST)/.stamp: $(SIM_CC_DIR)/.stamp $(shell find src/sim/test/luacmod -type f) src/packs/tests/luacmod/cmod.c
	rm -rf $(SIM_CMTEST)
	mkdir -p $(SIM_CMTEST)/app/lib/lua/sub $(SIM_CMTEST)/mods/sub
	cp src/sim/test/luacmod/main.lua src/sim/test/luacmod/manifest.json $(SIM_CMTEST)/app/
	for m in cmod sub/files nocopy alien; do echo "LeptOS's $$m" > $(SIM_CMTEST)/app/lib/lua/$$m.so; done
	$(SIM_CC_DIR)/simcc -Wall -Wextra -Werror -shared -o $(SIM_CMTEST)/mods/cmod.so src/packs/tests/luacmod/cmod.c
	$(SIM_CC_DIR)/simcc -Wall -Wextra -Werror -c -o $(SIM_CMTEST)/files.o src/sim/test/luacmod/csrc/files.c
	$(SIM_CC_DIR)/simcc -shared -o $(SIM_CMTEST)/mods/sub/files.so $(SIM_CMTEST)/files.o
	cp $(SIM_CMTEST)/mods/cmod.so $(SIM_CMTEST)/mods/extra.so
	echo 'int luaopen_alien(void *L) { return L != 0; }' > $(SIM_CMTEST)/alien.c
	$(SIM_CC) -shared -o $(SIM_CMTEST)/mods/alien.so $(SIM_CMTEST)/alien.c
	@touch $@

$(SIM_BIN)/lua: $(SIM_LUA_MOD_OBJS) $(SIM_LUA_OBJS) $(SIM_DL_OBJS) $(SIM_CJSON_OBJ) $(SIM_MINIZ_OBJ) \
                $(SIM_PX)/simlx.o $(SIM_PX_LIB) $(SIM_LEPTOS) $(SIM_LIBRAT)
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_CFLAGS) -o $@ $(SIM_LUA_MOD_OBJS) $(SIM_LUA_OBJS) $(SIM_DL_OBJS) $(SIM_CJSON_OBJ) \
	    $(SIM_MINIZ_OBJ) $(SIM_PX)/simlx.o $(SIM_PX_LIB) $(SIM_LEPTOS) $(SIM_LIBRAT) $(SIM_LIBS) $(SIM_DL) -lm \
	    $(SIM_EXE_FIX)

# LeptOS's shell and coreutils for the host, on LeptOS's own POSIX layer
# (src/user/posix), compiled against the host's headers. Every name the
# layer defines then gets the prefix lx_, in the layer and in the tools
# (objcopy --redefine-syms, list in rename.txt), so a tool's open() is
# LeptOS's: its descriptors, pipes and terminals, its file system.
# src/sim/posix/simlx.c starts it; src/sim/posix/lxstdio.c is its stdio. Without glibc's
# inline stat wrappers (__NO_INLINE__) and its fortified read
# (_FORTIFY_SOURCE), which would go to the host past the renaming.
$(SIM_PX)/raw/%.o: src/user/posix/%.c $(SIM_PX_HDRS) $(SIM_HDRS) mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_PX_CFLAGS) -Isrc/sim/posix/include -Isrc/user/posix -D__rat_dir=__dirstream \
	    -include src/sim/posix/lxhost.h -Wno-override-init -Wno-nonnull -Wno-nonnull-compare \
	    -Wno-sequence-point -Wno-sign-compare -c -o $@ $<
# syscalls.c defines environ for newlib (empty until posix_start fills
# it); on the host it would replace the C library's, which the host fills.
$(SIM_PX)/raw/syscalls.o: SIM_PX_CFLAGS += -Denviron=lx_newlib_environ
# Windows: posix.c's weak posix_stack_size, lxwin.c's (a PE program has no
# undefined weak names).
ifeq ($(SIM_HOST),windows)
$(SIM_PX)/raw/posix.o: SIM_PX_CFLAGS += -Dposix_stack_size=posix_stack_default
endif
# The layer's stdio (src/sim/posix/lxstdio.c), built and renamed with it.
$(SIM_PX)/raw/lxstdio.o: src/sim/posix/lxstdio.c src/sim/posix/include/stdio.h mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_PX_CFLAGS) -c -o $@ $<
# Windows: signal(), raise() and setenv() (lxwin.c), newlib's glob, fnmatch,
# regex and getopt, built and renamed with the layer.
$(SIM_PX)/raw/lxwin.o: src/sim/posix/lxwin.c mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_PX_CFLAGS) -c -o $@ $<
$(SIM_NL_SRC:%=$(SIM_PX)/raw/%.o): $(SIM_PX)/raw/%.o: $(SIM_NL_POSIX)/%.c mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_TP_CFLAGS) $(SIM_PX_INC) -I$(SIM_NL_POSIX) -c -o $@ $<
$(SIM_PX)/raw/getopt.o: $(SIM_NL_STDLIB)/getopt.c mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_TP_CFLAGS) $(SIM_PX_INC) -c -o $@ $<
# collate.c's error message, newlib's reentrant strerror: the plain one.
$(SIM_PX)/raw/collate.o: SIM_TP_CFLAGS += -D_REENT=0 -D'_strerror_r(r, e, i, d)=strerror(e)'
# The list: each name and, for MinGW, its .refptr.<name> (the pointer to
# it GCC puts in a shared section), so a renamed program's never merges
# with a host one's.
$(SIM_PX)/rename.txt: $(SIM_PX_RAW) mk/sim.mk
	{ $(SIM_NM) -g --defined-only $(SIM_PX_RAW) | awk 'NF == 3 { print $$3 }'; \
	  printf '%s\n' $(SIM_PX_STDIO); } | grep -vx 'environ\|main' | grep -v '^\.' | sort -u | \
	    awk '{ print $$1 " lx_" $$1; print ".refptr." $$1 " .refptr.lx_" $$1 }' > $@.new
	mv $@.new $@
$(SIM_PX)/%.o: $(SIM_PX)/raw/%.o $(SIM_PX)/rename.txt
	$(SIM_OBJCOPY) --redefine-syms=$(SIM_PX)/rename.txt $< $@
$(SIM_PX)/simlx.o: src/sim/posix/simlx.c $(SIM_HDRS) mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_SIMLX_CFLAGS) -Isrc/user/posix -c -o $@ $<
$(SIM_PX_LIB): $(SIM_PX_OBJS)
	rm -f $@
	$(SIM_AR) rcs $@ $^

# tar's compressed archives (src/user/mk/unz.mk): lib/unz on the layer,
# renamed like a tool; the two decoders under it only compute.
SIM_UNZ_FLAGS := -I$(SIM_TP)/zlib -I$(SIM_TP)/bzip2 -I$(SIM_TP)/xz-embedded/linux/include/linux \
                 -I$(SIM_TP)/xz-embedded/userspace \
                 -DXZ_DEC_CONCATENATED -DXZ_USE_CRC64 -DXZ_USE_SHA256 -DXZ_DEC_X86 -DXZ_DEC_ARM64
SIM_UNZ_TP    := $(patsubst $(SIM_TP)/%.c,$(SIM_TP_OBJ)/%.o,$(wildcard $(SIM_TP)/bzip2/*.c \
                   $(SIM_TP)/xz-embedded/linux/lib/xz/*.c))
$(SIM_UNZ_TP): $(SIM_TP_OBJ)/%.o: $(SIM_TP)/%.c mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_TP_CFLAGS) $(SIM_UNZ_FLAGS) -c -o $@ $<
$(SIM_DIR)/tools/unz/raw/unz.o: src/user/lib/unz/unz.c src/user/lib/unz/unz.h mk/sim.mk
	@mkdir -p $(dir $@)
	$(SIM_CC) $(SIM_PX_CFLAGS) $(SIM_UNZ_FLAGS) -c -o $@ $<
$(SIM_DIR)/tools/unz/unz.o: $(SIM_DIR)/tools/unz/raw/unz.o $(SIM_PX)/rename.txt
	$(SIM_OBJCOPY) --redefine-syms=$(SIM_PX)/rename.txt $< $@
SIM_TOOL_LIBS_tar := $(SIM_DIR)/tools/unz/unz.o $(SIM_UNZ_TP)

# A tool: its objects, renamed, then the layer, libleptos, libratsim;
# simlx.o by name, for its start (a constructor nothing calls).
# SIM_TOOL_LIBS_<tool>: more objects for one of them.
define sim_tool
SIM_TOOL_OBJS_$(1) := $$(patsubst src/user/apps/$(1)/%.c,$$(SIM_DIR)/tools/$(1)/%.o,$$(wildcard src/user/apps/$(1)/*.c))
$$(SIM_DIR)/tools/$(1)/raw/%.o: src/user/apps/$(1)/%.c $$(wildcard src/user/apps/$(1)/*.h) $$(SIM_PX_HDRS) mk/sim.mk
	@mkdir -p $$(dir $$@)
	$$(SIM_CC) $$(SIM_PX_CFLAGS) -Wno-unused-result -I$$(SIM_TP)/zlib -c -o $$@ $$<
$$(SIM_DIR)/tools/$(1)/%.o: $$(SIM_DIR)/tools/$(1)/raw/%.o $$(SIM_PX)/rename.txt
	$$(SIM_OBJCOPY) --redefine-syms=$$(SIM_PX)/rename.txt $$< $$@
$$(SIM_BIN)/$(1): $$(SIM_TOOL_OBJS_$(1)) $$(SIM_TOOL_LIBS_$(1)) $$(SIM_PX_LIB) $$(SIM_LEPTOS) $$(SIM_LIBRAT)
	@mkdir -p $$(dir $$@)
	$$(SIM_CC) $$(SIM_CFLAGS) -o $$@ $$(SIM_TOOL_OBJS_$(1)) $$(SIM_TOOL_LIBS_$(1)) $$(SIM_PX)/simlx.o $$(SIM_PX_LIB) \
	    $$(SIM_LEPTOS) $$(SIM_LIBRAT) $$(SIM_LIBS) -lm $$(SIM_EXE_FIX)
endef
$(foreach t,$(SIM_TOOLS),$(eval $(call sim_tool,$(t))))

# The sim root: the drive's files that are not programs (mk/drive.mk), and
# folders for /dev, /proc, /apps. Refreshed, never wiped (src/sim/mkroot.sh).
SIM_ROOT_ITEMS = $(DRIVE_DIR_ARGS) $(DRIVE_FILES) $(DRIVE_ETC_ARGS) $(DRIVE_DESKTOP_ARGS) \
    $(DRIVE_SHARED_DESKTOP_ARGS) $(DRIVE_FONT_ARGS) $(DRIVE_FORM_ARGS) $(DRIVE_LANG_ARGS) \
    $(DRIVE_ZONE_ARGS) $(DRIVE_HYPH_ARGS) $(DRIVE_SOUND_ARGS) $(DRIVE_ICON_ARGS) $(DRIVE_THEME_ARGS) $(DRIVE_LOCALE_ARGS)
SIM_ROOT_SRCS = $(foreach i,$(SIM_ROOT_ITEMS),$(if $(findstring =,$(i)),$(word 2,$(subst =, ,$(i))), \
                  $(if $(filter %/,$(i))$(findstring /:,$(i))$(findstring @,$(i)),,$(i))))
$(SIM_ROOT)/.stamp: src/sim/mkroot.sh $(SIM_ROOT_SRCS) mk/sim.mk mk/drive.mk
	@mkdir -p $(SIM_ROOT)
	$(file > $(SIM_DIR)/root.items,$(subst $(space),$(newline),$(strip $(SIM_ROOT_ITEMS))))
	$(SIM_MKROOT_ENV) sh src/sim/mkroot.sh $(SIM_ROOT) $(SIM_DIR)/root.items
	@touch $@

# Windows: NTFS keeps no modes, so the root's go beside it, in root.modes
# ("mode /path"), for simfs to take (src/sim/fs/simfs_win32.h); and its
# symbolic links are files simfs reads as links.
ifeq ($(SIM_HOST),windows)
SIM_MKROOT_ENV := MKROOT_LINKS=files
SIM_ROOT_MODES := $(SIM_DIR)/root.modes
$(SIM_ROOT_MODES): $(SIM_ROOT)/.stamp $(SIM_ROOT_BIN)
	(cd $(SIM_ROOT) && find . -mindepth 1 ! -name .stamp -printf '%m /%P\n') | sort > $@.new
	mv $@.new $@
sim: $(SIM_ROOT_MODES)
endif

$(SIM_BIN)/simgfx: src/sim/test/simgfx.c src/sim/simpng.h src/sim/simscreen.h $(SIM_LEPTOS_HOST) $(SIM_LIBRAT)
	@mkdir -p $(dir $@)
	$(SIM_LINK) $(SIM_EXE_FIX)

$(eval $(call sim_os_prog,simfstest,src/sim/test/simfstest.c,))

$(SIM_BIN)/simcalc: src/sim/test/simcalc.c src/sim/simpng.h $(SIM_LEPTOS_HOST) $(SIM_LIBRAT)
	@mkdir -p $(dir $@)
	$(SIM_LINK) $(SIM_EXE_FIX)

$(SIM_BIN)/simdriver: src/sim/test/simdriver.c src/sim/simpng.h $(SIM_LEPTOS_HOST) $(SIM_LIBRAT)
	@mkdir -p $(dir $@)
	$(SIM_LINK) $(SIM_EXE_FIX)

# The tests: the kernel (simtest), a window on the simulated screen
# (simgfx; SDL's dummy video driver: no window on the PC needed), the file
# system as jack (simfstest), a Lua app from its folder (luafs), the
# Calculator from its pack, typed into (simcalc), and, driven by their
# driver.txt (simdriver), the dialogs and the clipboard (luadlg), a
# terminal app (luaterm) and LeptOS's sh in a terminal (luash). Each run
# of the machine gets 120 s.
#
# Where the machine runs (SIM_CK) and its paths as its programs see them
# (SIM_CKW): on Linux, the build. SIM_HOST=windows, from WSL: the build
# copied to a folder on the PC's own disk (SIM_WIN_DIR, by default
# %TEMP%\leptos-sim; WSL's disk has neither the Unix sockets nor the file
# streams Windows programs need there), run through WSL's interop, paths
# in Windows form, the variables passed to Windows by WSLENV. The
# screenshots are left in that folder.
ifeq ($(SIM_HOST),windows)
SIM_WIN_TEMP = $(eval SIM_WIN_TEMP := $(shell cmd.exe /c 'echo %TEMP%' 2>/dev/null | tr -d '\r' | tr '\\' /))$(SIM_WIN_TEMP)
SIM_WIN_DIR ?= $(SIM_WIN_TEMP)/leptos-sim
SIM_CKW      = $(SIM_WIN_DIR)
SIM_CK       = $(eval SIM_CK := $(shell wslpath -u '$(SIM_WIN_DIR)'))$(SIM_CK)
SIM_CK_KERNEL = $(SIM_CK)/simkernel.exe
SIM_CK_TEST  = $(SIM_CKW)/simtest.exe
SIM_CK_APPS  = $(SIM_CKW)/test
sim_ck_lapp  = $(SIM_CKW)/lapps/$(notdir $(1))
SIM_CK_ENV   = WSLENV=SDL_VIDEODRIVER:SDL_AUDIODRIVER:LEPTOS_SIM_SHOTS:LEPTOS_SIM_CAPTURE:LEPTOS_SIM_CLIPBOARD
SIM_CK_LAPPS = $(CALC_LAPP) $(EDIT_LAPP) $(ARCHIVES_LAPP) $(IMAGEVIEW_LAPP) $(EPUB_LAPP) $(JUKEBOX_LAPP)
SIM_CK_COPY  = @test -n '$(SIM_WIN_TEMP)' || { echo "sim-check: no Windows TEMP folder (not WSL?)"; exit 1; }; \
    echo "sim-check: the Windows build in $(SIM_WIN_DIR)"; \
    rm -rf $(SIM_CK)/bin $(SIM_CK)/root $(SIM_CK)/root.owners $(SIM_CK)/root.modes $(SIM_CK)/lapps $(SIM_CK)/test $(SIM_CK)/cmtest && \
    mkdir -p $(SIM_CK)/lapps && cp $(SIMKERNEL) $(SIMTEST) $(SIM_ROOT_MODES) $(SIM_CK)/ && \
    cp -r $(SIM_BIN) $(SIM_ROOT) $(SIM_CK)/ && cp -r src/sim/test $(SIM_CK)/test && \
    cp -r $(SIM_CMTEST) $(SIM_CK)/cmtest && \
    cp $(SIM_CK_LAPPS) $(SIM_CK)/lapps/
else
SIM_CK       = $(SIM_DIR)
SIM_CKW      = $(SIM_DIR)
SIM_CK_KERNEL = $(SIMKERNEL)
SIM_CK_TEST  = $(SIMTEST)
SIM_CK_APPS  = $(CURDIR)/src/sim/test
sim_ck_lapp  = $(1)
SIM_CK_ENV   =
SIM_CK_COPY  =
endif
SIM_RUN = $(SIM_CK_ENV) SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy timeout 120 $(SIM_CK_KERNEL) \
    $(SIM_CKW)/bin/siminit --root $(SIM_CKW)/root
sim_case = $(2) > $(SIM_DIR)/$(1).log 2>&1; code=$$?; cat $(SIM_DIR)/$(1).log; \
    if [ $$code -ne 0 ] || grep -q '^FAIL' $(SIM_DIR)/$(1).log \
       $(if $(3),|| ! grep -q '$(3)' $(SIM_DIR)/$(1).log); then \
        echo "sim-check: $(1) failed ($$code)"; exit 1; fi
SIM_DRIVE = LEPTOS_SIM_SHOTS=$(SIM_CKW) $(SIM_RUN) --driver simdriver --app $(SIM_CK_APPS)

# LeptOS's own boot self-tests (src/drive/kernel/launch.list) that run
# here: the Lua sound module, the gfx ones, and the apps' --test (edit's
# and archives' run LeptOS's shell and tools); their files, from a pack
# or the source, in the root's /tmp/sim-check.
SIM_STAGE  = $(SIM_CK)/root/tmp/sim-check
SIM_SELF  := $(SIM_RUN) --as 0
sim-check: sim $(SIM_CMTEST)/.stamp $(CALC_LAPP) $(EDIT_LAPP) $(ARCHIVES_LAPP) $(IMAGEVIEW_LAPP) $(EPUB_LAPP) $(JUKEBOX_LAPP)
	$(SIM_CK_COPY)
	$(SIM_CK_ENV) $(SIM_CK_KERNEL) $(SIM_CK_TEST) > $(SIM_DIR)/simtest.log 2>&1; \
	    code=$$?; cat $(SIM_DIR)/simtest.log; \
	    if [ $$code -ne 0 ] || grep -q '^FAIL' $(SIM_DIR)/simtest.log; then \
	        echo "sim-check: simtest failed"; exit 1; fi
	$(SIM_CK_ENV) SDL_VIDEODRIVER=dummy LEPTOS_SIM_CAPTURE=$(SIM_CKW)/simscreen.png \
	    $(SIM_CK_KERNEL) $(SIM_CKW)/bin/siminit --root $(SIM_CKW)/root $(SIM_CKW)/bin/simgfx $(SIM_CKW) \
	    > $(SIM_DIR)/simgfx.log 2>&1; \
	    code=$$?; cat $(SIM_DIR)/simgfx.log; \
	    if [ $$code -ne 0 ] || grep -q '^FAIL' $(SIM_DIR)/simgfx.log; then \
	        echo "sim-check: simgfx failed"; exit 1; fi
	@$(call sim_case,simfstest,$(SIM_RUN) --as 1000 simfstest)
	@$(call sim_case,simfskeep,$(SIM_RUN) --as 1000 simfstest keep)
	@$(call sim_case,simfskept,$(SIM_RUN) --as 1000 simfstest kept)
	@$(call sim_case,luafs,$(SIM_RUN) --app $(SIM_CK_APPS)/luafs)
	@$(call sim_case,simcmod,$(SIM_RUN) --cmodules $(SIM_CKW)/cmtest/mods --app $(SIM_CKW)/cmtest/app,simcmod: all passed)
	@$(call sim_case,simcalc,LEPTOS_SIM_SHOTS=$(SIM_CKW) $(SIM_RUN) --lapp $(call sim_ck_lapp,$(CALC_LAPP)) --driver simcalc)
	@$(call sim_case,luadlg,LEPTOS_SIM_CLIPBOARD="from the PC" $(SIM_DRIVE)/luadlg,luadlg: 0 failure)
	@$(call sim_case,luaterm,$(SIM_DRIVE)/luaterm)
	@$(call sim_case,luash,$(SIM_DRIVE)/luash)
	@rm -rf $(SIM_STAGE) && mkdir -p $(SIM_STAGE)/img && \
	    cp src/packs/tests/lua/gfxwaittest.lua src/packs/tests/lua/gfximagetest.lua \
	       src/packs/tests/lua/mgfluatest.lua src/packs/tests/lua/gameluatest.lua \
	       src/packs/tests/lua/cliptest.lua $(SIM_STAGE)/ && \
	    mkdir -p $(SIM_STAGE)/game && cp src/packs/tests/game/*.json $(SIM_STAGE)/game/ && \
	    cp third_party/libjpeg/testorig.jpg third_party/libpng/pngtest.png $(SIM_STAGE)/img/ && \
	    chmod -R a+rX $(SIM_STAGE)      # read as user 1000, too; a shared folder's files may refuse others
	@$(call sim_case,soundtest,$(SIM_SELF) lua /soundtest.lua)
	@$(call sim_case,gfxwaittest,$(SIM_SELF) lua /tmp/sim-check/gfxwaittest.lua)
	@$(call sim_case,gfximagetest,$(SIM_SELF) lua /tmp/sim-check/gfximagetest.lua)
	@$(call sim_case,cliptest,$(SIM_RUN) --as 1000 lua /tmp/sim-check/cliptest.lua \
	    /tmp/sim-check/img/pngtest.png,cliptest.lua: all passed)
	@$(call sim_case,mgfluatest,$(SIM_SELF) lua /tmp/sim-check/mgfluatest.lua,mgfluatest: all passed)
	@$(call sim_case,gameluatest,$(SIM_SELF) env HOME=/tmp/gameluatest LEPT_APP=gluatest \
	    LEPT_APP_DIR=/tmp/sim-check/game LANG=de_DE.UTF-8 lua /tmp/sim-check/gameluatest.lua,gameluatest: all passed)
	@$(call sim_case,edit,$(SIM_SELF) --mount $(call sim_ck_lapp,$(EDIT_LAPP)) lua /apps/edit/share/edit/edit.lua --test)
	@$(call sim_case,archives,$(SIM_SELF) --mount $(call sim_ck_lapp,$(ARCHIVES_LAPP)) \
	    lua /apps/archives/share/archives/archives.lua --test)
	@$(call sim_case,imageview,$(SIM_SELF) --mount $(call sim_ck_lapp,$(IMAGEVIEW_LAPP)) \
	    lua --pack /apps/imageview /apps/imageview/main.lua --test /tmp/sim-check/img)
	@$(call sim_case,epubreader,$(SIM_SELF) --mount $(call sim_ck_lapp,$(EPUB_LAPP)) \
	    lua --pack /apps/epubreader /apps/epubreader/share/epubreader/epubreader.lua --test)
	@$(call sim_case,luamodules,$(SIM_SELF) lua -m app,save_config(t): saves them)
	@$(call sim_case,imageviewunit,$(SIM_SELF) --mount $(call sim_ck_lapp,$(IMAGEVIEW_LAPP)) \
	    lua --test /apps/imageview,lua --test: 2 file)
	@$(call sim_case,jukebox,$(SIM_SELF) --mount $(call sim_ck_lapp,$(JUKEBOX_LAPP)) lua /apps/jukebox/share/jukebox/jukebox.lua \
	    --test /usr/share/sounds/test-523hz.mp3 /usr/share/sounds/test-784hz.flac /tmp/chime.wav)
	@rm -rf $(SIM_STAGE)
	@echo "sim-check: all passed"
