# src/user/mk/ffi.mk (included by src/user/Makefile).
#
# libffi 3.8.3 (third_party/libffi, unmodified): calling a C function
# whose signature is only known at run time, and closures (C function
# pointers made at run time). As a library, libffi.a, which
# mk/sharedlibs.mk makes /lib/libffi.so.
#
#   the sources   upstream's for x86_64 Linux (configure.host): prep_cif,
#                 types, raw_api, java_raw_api, x86/ffi64 and unix64.S
#                 (the System V ABI), x86/ffiw64 and win64.S (the
#                 Microsoft x64 ABI, FFI_WIN64, which x86-64 Linux has too)
#   fficonfig.h   lib/ffi/fficonfig.h, as configure would write it
#   ffi.h         generated from include/ffi.h.in, as configure does (the
#                 sed below), with ffitarget.h beside it: in FFI_INC, the
#                 headers a program using libffi includes
#   closures      lib/ffi/leptos_closures.c instead of upstream's
#                 closures.c and tramp.c, which map files LeptOS cannot
#                 (see there)
#
# -fPIC: one archive serves static programs and the shared library.
FFI_DIR      := $(THIRD_PARTY)/libffi
FFI_GEN      := $(BUILD_DIR)/app/lib/ffi
FFI_INC      := $(FFI_GEN)/include
FFI_HEADERS  := $(FFI_INC)/ffi.h $(FFI_INC)/ffitarget.h
FFI_LIB      := $(BUILD_DIR)/app/lib/libffi.a
FFI_CFLAGS   := -I$(FFI_INC)
FFI_SRC      := src/prep_cif.c src/types.c src/raw_api.c src/java_raw_api.c \
                src/x86/ffi64.c src/x86/unix64.S src/x86/ffiw64.c src/x86/win64.S
FFI_OBJS     := $(patsubst %,$(FFI_GEN)/%.o,$(basename $(FFI_SRC))) $(FFI_GEN)/leptos_closures.o
FFI_BUILD_CFLAGS := -Ilib/ffi $(FFI_CFLAGS) -I$(FFI_DIR)/include -I$(FFI_DIR)/src/x86 -fPIC \
                    -Wno-unused-parameter -Wno-sign-compare -Wno-implicit-fallthrough \
                    -Wno-deprecated-declarations -Wno-empty-body

# configure's substitutions for x86_64: TARGET X86_64, long double, no
# trampoline table (that is Apple's), the version.
$(FFI_INC)/ffi.h: $(FFI_DIR)/include/ffi.h.in mk/ffi.mk
	@mkdir -p $(dir $@)
	sed -e 's/@VERSION@/3.8.3/' -e 's/@TARGET@/X86_64/' -e 's/@HAVE_LONG_DOUBLE@/1/' \
	    -e 's/@FFI_VERSION_STRING@/3.8.3/' -e 's/@FFI_VERSION_NUMBER@/30803/' \
	    -e 's/@FFI_EXEC_TRAMPOLINE_TABLE@/0/' $< > $@.new
	@if grep -n '@[A-Z_]*@' $@.new; then echo "ffi.h: a substitution is missing"; exit 1; fi
	mv $@.new $@
$(FFI_INC)/ffitarget.h: $(FFI_DIR)/src/x86/ffitarget.h
	@mkdir -p $(dir $@)
	cp $< $@

FFI_DEPS := $(FFI_HEADERS) lib/ffi/fficonfig.h $(wildcard $(FFI_DIR)/include/*.h $(FFI_DIR)/src/x86/*.h) Makefile mk/ffi.mk
$(FFI_GEN)/src/%.o: $(FFI_DIR)/src/%.c $(FFI_DEPS)
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(FFI_BUILD_CFLAGS) -c $< -o $@
$(FFI_GEN)/src/%.o: $(FFI_DIR)/src/%.S $(FFI_DEPS)
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(FFI_BUILD_CFLAGS) -c $< -o $@
$(FFI_GEN)/leptos_closures.o: lib/ffi/leptos_closures.c $(FFI_DEPS)
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(FFI_BUILD_CFLAGS) -c $< -o $@
$(FFI_LIB): $(FFI_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
