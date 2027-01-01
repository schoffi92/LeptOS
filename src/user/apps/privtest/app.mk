# privtest's programs and libraries (LP6: a pack's own native libraries).
# privtest itself is an ordinary app; these are built here, by hand:
#
#   libpriv2.so    a private library
#   libpriv.so     a private library that needs libpriv2.so (RUNPATH $ORIGIN)
#   privlib        needs libpriv.so (RUNPATH $ORIGIN/../lib): starts
#   privescape     the same, RUNPATH $ORIGIN/../../../tmp/privlib: out of
#                  the pack, so ld.so does not look there
#
# The tests pack ships them as bin/privlib, bin/privescape and lib/.
# Literal paths to libc.so: this file is read before sharedlibs.mk.
PRIV_DIR  := $(BUILD_DIR)/privtest
PRIV_TEST := $(PRIV_DIR)/libpriv.so $(PRIV_DIR)/libpriv2.so $(PRIV_DIR)/privlib $(PRIV_DIR)/privescape
APP_LIBS_privtest :=
$(PRIV_DIR)/%.o: apps/privtest/lib/%.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -fPIC -c $< -o $@
$(PRIV_DIR)/libpriv2.so: $(PRIV_DIR)/priv2.o
	$(LD) $(SO_LDFLAGS) -soname libpriv2.so -o $@ $<
$(PRIV_DIR)/libpriv.so: $(PRIV_DIR)/priv.o $(PRIV_DIR)/libpriv2.so
	$(LD) $(SO_LDFLAGS) -soname libpriv.so -rpath '$$ORIGIN' -o $@ $^
PRIV_LINK = $(LD) $(DYN_LDFLAGS) --gc-sections -u main -o $@ $(BUILD_DIR)/app/posix/crt0_dyn.asm.o \
            $< $(PRIV_DIR)/libpriv.so --as-needed $(BUILD_DIR)/libc.so --no-as-needed $(LIBGCC)
$(PRIV_DIR)/privlib: $(PRIV_DIR)/privmain.o $(PRIV_DIR)/libpriv.so $(BUILD_DIR)/libc.so \
                     $(BUILD_DIR)/app/posix/crt0_dyn.asm.o
	$(PRIV_LINK) -rpath '$$ORIGIN/../lib'
$(PRIV_DIR)/privescape: $(PRIV_DIR)/privmain.o $(PRIV_DIR)/libpriv.so $(BUILD_DIR)/libc.so \
                        $(BUILD_DIR)/app/posix/crt0_dyn.asm.o
	$(PRIV_LINK) -rpath '$$ORIGIN/../../../tmp/privlib'
all: $(PRIV_TEST)
