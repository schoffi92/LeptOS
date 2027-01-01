# src/user/apps/mkpack/app.mk - this app's own build settings (included by
# src/user/Makefile, after the libraries).
#
# /bin/mkpack: tools/mkpack/mkpack.c. The system's libraries by soname
# (mk/libversions.mk) are what it lets a pack's programs need, as in
# mk/tools.mk.
APP_LIBS_mkpack := $(SIGN_LIB) $(MONO_LIB)
$(BUILD_DIR)/app/apps/mkpack/%.o: APP_CFLAGS += $(MONO_CFLAGS) -I../.. -I$(THIRD_PARTY)/lua \
    -DMKPACK_SYSLIBS='"$(foreach x,$(SHLIB_NAMES),$(call shlib_soname,$(x)))"'
$(BUILD_DIR)/app/apps/mkpack/mkpack.o: ../../tools/mkpack/mkpack.c ../../mk/libversions.mk
