# src/user/mk/mgf.mk (included by src/user/Makefile).
#
# MGF, the Micro Graphical Framework (lib/mgf: widgets, windows, the main
# loop; mgf.h): -fPIC, into libmgf.a, which mk/sharedlibs.mk makes
# /lib/libmgf.so of, on libgfx.so (windows, drawing, the theme) and
# libimage.so (the image control), libintl.so (.ui forms' text).
MGF_LIB    := $(BUILD_DIR)/app/lib/libmgf.a
MGF_SRC    := $(wildcard lib/mgf/*.c)
MGF_OBJ    := $(patsubst lib/mgf/%.c,$(BUILD_DIR)/app/lib/mgf/%.o,$(MGF_SRC))
MGF_CFLAGS := -Ilib/mgf

$(BUILD_DIR)/app/lib/mgf/%.o: lib/mgf/%.c $(wildcard lib/mgf/*.h) lib/gfx.h lib/namecmp.h lib/uitheme.h lib/image.h \
                              lib/uiform.h lib/xml.h lib/ttf.h Makefile mk/mgf.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -fPIC -c $< -o $@
$(MGF_LIB): $(MGF_OBJ)
	$(AR) rcs $@.new $^
	mv $@.new $@
