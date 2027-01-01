# libpacktest's packs' programs (LP7: library packs). libpacktest itself is
# an ordinary app; these are built here and packed by the tests pack
# (src/packs/tests/pack.mk: tlib.lapp, tlibapp.lapp, tlibnew.lapp,
# tlibbad.lapp, loose on the drive):
#
#   libtlib.so.1.2.0   the library pack's library, soname libtlib.so.1
#   tlibapp            needs it (no RUNPATH: it is in /lib once installed)
#
# Literal paths to libc.so: this file is read before sharedlibs.mk.
TLIB_DIR  := $(BUILD_DIR)/libpacktest
TLIB_TEST := $(TLIB_DIR)/libtlib.so.1.2.0 $(TLIB_DIR)/tlibapp
$(TLIB_DIR)/%.o: apps/libpacktest/lib/%.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -fPIC -c $< -o $@
$(TLIB_DIR)/libtlib.so.1.2.0: $(TLIB_DIR)/tlib.o
	$(LD) $(SO_LDFLAGS) -soname libtlib.so.1 -o $@ $<
$(TLIB_DIR)/tlibapp: $(TLIB_DIR)/tlibapp.o $(TLIB_DIR)/libtlib.so.1.2.0 $(BUILD_DIR)/libc.so \
                     $(BUILD_DIR)/app/posix/crt0_dyn.asm.o
	$(LD) $(DYN_LDFLAGS) --gc-sections -u main -o $@ $(BUILD_DIR)/app/posix/crt0_dyn.asm.o \
	    $< $(TLIB_DIR)/libtlib.so.1.2.0 --as-needed $(BUILD_DIR)/libc.so --no-as-needed $(LIBGCC)
all: $(TLIB_TEST)
