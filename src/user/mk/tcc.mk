# src/user/mk/tcc.mk (included by src/user/Makefile).
#
# TinyCC (third_party/tinycc, unmodified): a C compiler, assembler and
# linker in one, as a library (libtcc.a, which mk/sharedlibs.mk makes
# /lib/libtcc.so) and the tcc program on it (apps/tcc). Configured by
# lib/tcc/config.h, which upstream's configure would write.
#
#   libtcc   libtcc.c alone: it includes the rest (upstream's ONE_SOURCE
#            build), with -Dtcc_new=tcc_new_upstream: lib/tcc/leptos_tcc.c
#            is the real tcc_new (it takes back TinyCC's __linux__).
#   tccdefs_.h  TinyCC's predefined macros (include/tccdefs.h), and ours
#            after them (lib/tcc/leptos_defs.h), as a C string, made with upstream's own converter (conftest.c built
#            with -DC2STR) on the build machine.
#   libtcc1.a  the helpers compiled programs call (long double and 64-bit
#            conversions, alloca, atomics, va_list; test coverage), built
#            here with our gcc the way upstream's lib/Makefile lists them for
#            a native x86-64 Linux compiler; tcc links it into every program
#            it makes.
#   runmain.o  tcc -run's start code (constructors, main, exit), beside
#            libtcc1.a. Not in it, unlike upstream: its exit and atexit
#            would be taken before libc.so's in any program that calls them,
#            and they need the compiler itself (__rt_exit).
#   crti.o, crtn.o  empty: TinyCC links them around every program, as on
#            Linux; LeptOS's start code needs nothing there. crt1.o is
#            crt0_dyn (the start code of our own dynamically linked apps).

# The build machine's compiler, for c2str (the top Makefile does not pass it down).
HOSTCC       ?= gcc
TCC_DIR      := $(THIRD_PARTY)/tinycc
TCC_GEN      := $(BUILD_DIR)/app/lib/tcc
TCC_LIB      := $(BUILD_DIR)/app/lib/libtcc.a
# -iquote: "config.h" must be ours, though other libraries on the app
# include path (-I) have one too.
TCC_CFLAGS   := -iquote lib/tcc -iquote $(TCC_GEN) -I$(TCC_DIR)
TCC_OBJS     := $(TCC_GEN)/libtcc.o $(TCC_GEN)/leptos_tcc.o
TCC_C2STR    := $(TCC_GEN)/c2str
LIBTCC1      := $(TCC_GEN)/libtcc1.a
TCC_CRT_EMPTY := $(TCC_GEN)/crti.o $(TCC_GEN)/crtn.o
TCC_RUNMAIN  := $(TCC_GEN)/runmain.o

$(TCC_C2STR): $(TCC_DIR)/conftest.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -DC2STR $< -o $@
$(TCC_GEN)/tccdefs_.h: $(TCC_DIR)/include/tccdefs.h lib/tcc/leptos_defs.h $(TCC_C2STR)
	cat $(TCC_DIR)/include/tccdefs.h lib/tcc/leptos_defs.h > $@.in
	$(TCC_C2STR) $@.in $@

# Upstream builds it with -Wno-pointer-sign and friends; its sources are
# not ours to tidy.
TCC_WARN := -Wno-unused-parameter -Wno-sign-compare -Wno-implicit-fallthrough -Wno-missing-field-initializers \
            -Wno-unused-function -Wno-unused-but-set-variable -Wno-pointer-sign -Wno-old-style-declaration \
            -Wno-unused-result -Wno-cast-function-type -Wno-format-truncation -Wno-misleading-indentation
$(TCC_GEN)/libtcc.o: $(TCC_DIR)/libtcc.c $(wildcard $(TCC_DIR)/*.c $(TCC_DIR)/*.h) lib/tcc/config.h \
                     $(TCC_GEN)/tccdefs_.h Makefile mk/tcc.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(TCC_CFLAGS) -fPIC $(TCC_WARN) -DONE_SOURCE=1 -Dtcc_new=tcc_new_upstream -c $< -o $@
$(TCC_GEN)/leptos_tcc.o: lib/tcc/leptos_tcc.c lib/tcc/config.h Makefile mk/tcc.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(TCC_CFLAGS) -fPIC -c $< -o $@
$(TCC_LIB): $(TCC_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@

# libtcc1.a: upstream's OBJ-x86_64 for a native compiler (libtcc1,
# stdatomic, atomic, builtin, alloca, alloca-bt, tcov, va_list, dsohandle),
# but for runmain (above). -fPIC, as upstream builds it: tcc -run puts code above 4 GiB,
# out of reach of 32-bit absolute addresses. No unwind tables. And ours:
# leptos_rt.c, what leptos_defs.h declares.
LIBTCC1_SRC  := libtcc1.c stdatomic.c atomic.S builtin.c alloca.S alloca-bt.S tcov.c va_list.c dsohandle.c
LIBTCC1_OBJS := $(patsubst %,$(TCC_GEN)/rt/%.o,$(basename $(LIBTCC1_SRC)) leptos_rt)
LIBTCC1_FLAGS := -O2 -fPIC -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables \
                 -fno-omit-frame-pointer -I$(TCC_DIR) -Wno-unused-function -Wno-unused-variable
$(TCC_GEN)/rt/%.o: $(TCC_DIR)/lib/%.c Makefile mk/tcc.mk
	@mkdir -p $(dir $@)
	$(CC) $(LIBTCC1_FLAGS) -isystem $(NEWLIB_INCLUDE) -isystem $(GCC_INCLUDE) -c $< -o $@
$(TCC_GEN)/rt/leptos_rt.o: lib/tcc/leptos_rt.c Makefile mk/tcc.mk
	@mkdir -p $(dir $@)
	$(CC) $(LIBTCC1_FLAGS) -Wall -Wextra -c $< -o $@
$(TCC_GEN)/rt/%.o: $(TCC_DIR)/lib/%.S Makefile mk/tcc.mk
	@mkdir -p $(dir $@)
	$(CC) $(LIBTCC1_FLAGS) -c $< -o $@
$(LIBTCC1): $(LIBTCC1_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
$(TCC_RUNMAIN): $(TCC_GEN)/rt/runmain.o
	cp $< $@

$(TCC_CRT_EMPTY): Makefile mk/tcc.mk
	@mkdir -p $(dir $@)
	$(CC) -c -x c /dev/null -o $@
