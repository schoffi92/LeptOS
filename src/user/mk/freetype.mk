# src/user/mk/freetype.mk (included by src/user/Makefile, after zlib.mk and
# png.mk, whose settings it uses).
#
# FreeType 2.15 (unmodified), the font engine: /lib/libfreetype.so
# (mk/sharedlibs.mk), and NetSurf's text. Every font format of the stock
# build but Apple's HVF (lib/freetype/leptos_ftmodule.h lists the modules;
# leptos_ftoption.h sets the options: compressed fonts with our zlib,
# colour bitmap glyphs with our libpng). Each module from its one-file form
# (e.g. src/sfnt/sfnt.c), and the base files of the stock build, so the
# whole public API is there.
#
# -fPIC (after APP_CFLAGS' -fno-pic): one archive for the shared library
# and for static programs.
FT_DIR     := $(THIRD_PARTY)/freetype
FT_LIB     := $(BUILD_DIR)/app/lib/libfreetype.a
FT_MODULES := autofit/autofit truetype/truetype sfnt/sfnt psnames/psnames smooth/smooth raster/raster \
              cache/ftcache type1/type1 cff/cff cid/type1cid pfr/pfr type42/type42 winfonts/winfnt \
              pcf/pcf bdf/bdf psaux/psaux pshinter/pshinter sdf/sdf svg/svg gzip/ftgzip lzw/ftlzw
FT_BASE    := ftsystem ftinit ftdebug ftbase ftbbox ftbdf ftbitmap ftcid ftfstype ftgasp ftglyph \
              ftgxval ftmm ftotval ftpatent ftpfr ftstroke ftsynth fttype1 ftwinfnt
FT_OBJS    := $(addprefix $(BUILD_DIR)/app/lib/freetype/,$(addsuffix .o,$(FT_MODULES) $(addprefix base/,$(FT_BASE))))
FT_CFLAGS  := -Ilib/freetype -I$(FT_DIR)/include \
              '-DFT_CONFIG_OPTIONS_H=<leptos_ftoption.h>' '-DFT_CONFIG_MODULES_H=<leptos_ftmodule.h>'

$(BUILD_DIR)/app/lib/freetype/%.o: $(FT_DIR)/src/%.c lib/freetype/leptos_ftoption.h \
                                   lib/freetype/leptos_ftmodule.h $(PNG_CONF) Makefile mk/freetype.mk
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $(FT_CFLAGS) $(PNG_CFLAGS) -fPIC -DFT2_BUILD_LIBRARY -Wno-unused-parameter \
	    -Wno-sign-compare -Wno-implicit-fallthrough -c $< -o $@
$(FT_LIB): $(FT_OBJS)
	$(AR) rcs $@.new $^
	mv $@.new $@
