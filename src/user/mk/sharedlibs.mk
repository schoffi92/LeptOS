# src/user/mk/sharedlibs.mk - the shared C and graphics libraries, and the
# POSIX apps linked against them (included by src/user/Makefile, after the
# app.mk files). See docs/shared_libraries.md.
#
#   libc.so    newlib (C library and libm), the POSIX layer, the filesystem
#              client: everything a POSIX app links from LIBC_SRC
#   libgfx.so  windows, fonts, themes, forms, sound: LIBGFX_SRC; it needs
#              libc.so
#   libtls.so  Mbed TLS and TF-PSA-Crypto, our TLS layer and HTTP client
#              (lib/tls.c, lib/httpc.c), the OpenSSL API over Mbed TLS
#              (lib/ossl); it needs libc.so
#   libcurl.so libcurl; it needs libtls.so and libz.so
#   libz.so    zlib
#   libpng.so  libpng; it needs libz.so
#   libjpeg.so IJG libjpeg
#   libcjson.so cJSON
#   libexpat.so expat, the XML parser
#   libfreetype.so FreeType, the font engine; it needs libpng.so and
#              libz.so
#   liblept2d.so vector drawing (lib/lept2d); it needs libfreetype.so
#   libtextlayout.so paragraphs set into lines (lib/textlayout); it needs
#              liblept2d.so
#   libpdfout.so writing PDF files (lib/pdfout); it needs liblept2d.so,
#              libjpeg.so and libz.so
#   liboffice.so DOCX and ODT files (lib/office); it needs the three above,
#              libexpat.so, libimage.so and libz.so
#   libsheet.so spreadsheets: cells, formulas (lib/sheet)
#   libmail.so  mail: messages, IMAP, SMTP (lib/mail)
#   libpim.so   calendars and contacts, CalDAV and CardDAV (lib/pim)
#   libprint.so printing: printers, jobs, the dialog (lib/print)
#   libogg.so  the Ogg container (libogg)
#   libvorbis.so the Vorbis codec; it needs libogg.so
#   libvorbisfile.so reading .ogg files to PCM; it needs libvorbis.so
#   libvorbisenc.so the Vorbis encoder's set-up; it needs libvorbis.so
#   libaudiodec.so sound files (lib/audiodec.h): WAV, MP3, FLAC, Ogg
#              Vorbis; it needs libvorbisfile.so
#   libsharpyuv.so RGB to YUV for the WebP encoder
#   libwebp.so WebP images, decoding and encoding; it needs libsharpyuv.so
#   libwebpdemux.so, libwebpmux.so reading and writing the WebP container
#              (animations, metadata); they need libwebp.so
#   libimage.so images (lib/image.h): PNG, JPEG, GIF, BMP, TGA, PNM, WebP (writes PNG);
#              it needs libwebpdemux.so and libz.so
#   libintl.so message translation (lib/libintl.h: gettext, ngettext, ...),
#              ours; it needs libc.so (the user's language: lib/userdir.c)
#   libtcc.so  TinyCC: compile C to memory and run it, or to programs
#   libffi.so  libffi: calls described at run time, closures
#   libmonocypher.so Monocypher: Ed25519, X25519, BLAKE2b, ChaCha20-Poly1305
#   liblua.so  Lua: the interpreter, compiler and standard libraries
#              (lua.h, lauxlib.h, lualib.h), for any app that runs Lua code
#   libSDL2.so SDL 2 with our video, audio and filesystem drivers
#              (docs/sdl2.md); it needs libgfx.so
#   libGL.so   OpenGL 1.1, ours (lib/gl, docs/opengl.md); it needs
#              libgfx.so (lglSwapWindow)
#   libGLU.so  GLU, ours (lib/glu): matrix helpers, mipmaps, quadrics;
#              it needs libGL.so
#   libdav1d.so dav1d, the AV1 video decoder (mk/dav1d.mk); exports only
#              its dav1d_ API
#   libavutil.so, libswresample.so, libswscale.so, libavcodec.so,
#   libavformat.so, libavfilter.so, libavdevice.so
#              FFmpeg (mk/ffmpeg.mk, docs/video.md): decoding, encoding,
#              containers, filters; each needs the ones before it (as
#              FF_DEPS_<lib> below says), and libz.so
#
# Each records its soname, lib<x>.so.<ABI> (mk/libversions.mk), which is
# what a program linked against it will ask ld.so for. In the build tree
# they keep their plain names (libz.so); on the drive they are
# lib<x>.so.<VERSION>, with the soname and the plain name as links to it
# (mk/drive.mk).
#
# Every POSIX app is dynamically linked, unless its apps/<app>/app.mk says
#
#   APP_STATIC_<app> := 1
#
# which links it static (the rule in the Makefile), with its own copy of
# everything: for an app that must run where /lib cannot be read (a boot
# module, say: none is today). A dynamic app still links its other
# third-party archives (Lua, libgit2, NetSurf's, ...) into itself.

LIBC_SO      := $(BUILD_DIR)/libc.so
LIBGFX_SO    := $(BUILD_DIR)/libgfx.so
LIBTLS_SO    := $(BUILD_DIR)/libtls.so
LIBCURL_SO   := $(BUILD_DIR)/libcurl.so
LIBZ_SO      := $(BUILD_DIR)/libz.so
LIBPNG_SO    := $(BUILD_DIR)/libpng.so
LIBJPEG_SO   := $(BUILD_DIR)/libjpeg.so
LIBCJSON_SO  := $(BUILD_DIR)/libcjson.so
LIBEXPAT_SO  := $(BUILD_DIR)/libexpat.so
LIBLUA_SO    := $(BUILD_DIR)/liblua.so
LIBFREETYPE_SO := $(BUILD_DIR)/libfreetype.so
LIBLEPT2D_SO := $(BUILD_DIR)/liblept2d.so
LIBTEXTLAYOUT_SO := $(BUILD_DIR)/libtextlayout.so
LIBPDFOUT_SO := $(BUILD_DIR)/libpdfout.so
LIBOFFICE_SO := $(BUILD_DIR)/liboffice.so
LIBSHEET_SO  := $(BUILD_DIR)/libsheet.so
LIBMAIL_SO   := $(BUILD_DIR)/libmail.so
LIBPIM_SO    := $(BUILD_DIR)/libpim.so
LIBPRINT_SO  := $(BUILD_DIR)/libprint.so
LIBOGG_SO    := $(BUILD_DIR)/libogg.so
LIBVORBIS_SO := $(BUILD_DIR)/libvorbis.so
LIBVORBISFILE_SO := $(BUILD_DIR)/libvorbisfile.so
LIBVORBISENC_SO := $(BUILD_DIR)/libvorbisenc.so
LIBAUDIODEC_SO := $(BUILD_DIR)/libaudiodec.so
LIBSHARPYUV_SO := $(BUILD_DIR)/libsharpyuv.so
LIBWEBP_SO   := $(BUILD_DIR)/libwebp.so
LIBWEBPDEMUX_SO := $(BUILD_DIR)/libwebpdemux.so
LIBWEBPMUX_SO := $(BUILD_DIR)/libwebpmux.so
LIBIMAGE_SO  := $(BUILD_DIR)/libimage.so
LIBTCC_SO    := $(BUILD_DIR)/libtcc.so
LIBFFI_SO    := $(BUILD_DIR)/libffi.so
LIBMONO_SO   := $(BUILD_DIR)/libmonocypher.so
LIBINTL_SO   := $(BUILD_DIR)/libintl.so
LIBMGF_SO    := $(BUILD_DIR)/libmgf.so
LIBGAME_SO   := $(BUILD_DIR)/libgame.so
LIBDAEMON_SO := $(BUILD_DIR)/libdaemon.so
LIBSOUND_SO  := $(BUILD_DIR)/libsound.so
LIBSDL2_SO   := $(BUILD_DIR)/libSDL2.so
LIBGL_SO     := $(BUILD_DIR)/libGL.so
LIBGLU_SO    := $(BUILD_DIR)/libGLU.so
LIBDAV1D_SO  := $(BUILD_DIR)/libdav1d.so
FF_SOS       := $(foreach n,$(FF_NAMES),$(BUILD_DIR)/lib$(n).so)
SHARED_LIBS  := $(LIBC_SO) $(LIBGFX_SO) $(LIBTLS_SO) $(LIBCURL_SO) \
                $(LIBZ_SO) $(LIBPNG_SO) $(LIBJPEG_SO) $(LIBCJSON_SO) $(LIBEXPAT_SO) $(LIBLUA_SO) \
                $(LIBFREETYPE_SO) $(LIBLEPT2D_SO) $(LIBTEXTLAYOUT_SO) $(LIBPDFOUT_SO) $(LIBOFFICE_SO) $(LIBSHEET_SO) $(LIBMAIL_SO) $(LIBPIM_SO) $(LIBPRINT_SO) $(LIBOGG_SO) $(LIBVORBIS_SO) $(LIBVORBISFILE_SO) $(LIBVORBISENC_SO) \
                $(LIBAUDIODEC_SO) $(LIBSHARPYUV_SO) $(LIBWEBP_SO) $(LIBWEBPDEMUX_SO) $(LIBWEBPMUX_SO) \
                $(LIBIMAGE_SO) $(LIBTCC_SO) $(LIBFFI_SO) $(LIBMONO_SO) $(LIBSDL2_SO) $(LIBINTL_SO) $(LIBMGF_SO) $(LIBGAME_SO) $(LIBDAEMON_SO) $(LIBSOUND_SO) $(LIBGL_SO) $(LIBGLU_SO) \
                $(LIBDAV1D_SO) $(FF_SOS)

# A new ABI number changes the soname: relink the libraries, and with them
# the programs (which depend on SHARED_LIBS), so they record the new one.
$(SHARED_LIBS): ../../mk/libversions.mk

# The order a program is linked with them: each before the ones it needs.
# (SHLIB_LINK_ORDER in mk/libversions.mk, shared with the devkit.)
SHARED_LINK_ORDER := $(foreach x,$(SHLIB_LINK_ORDER),$(BUILD_DIR)/lib$(x).so)

# The archives the third-party libraries are made of: a dynamic app links
# the library instead (a static one still links the archives). Their
# objects are built -fPIC (mk/mbedtls.mk, net.mk, curl.mk, zlib.mk,
# png.mk, jpeg.mk, cjson.mk, expat.mk, lua.mk, freetype.mk, lept2d.mk, ogg.mk, audiodec.mk,
# webp.mk, image.mk, tcc.mk, ffi.mk, monocypher.mk, sdl2.mk, gl.mk, glu.mk,
# dav1d.mk), so one set serves both, as with newlib.
# (FFmpeg has no archives: it is built shared only, mk/ffmpeg.mk.)
SHARED_ARCHIVES := $(MBEDTLS_LIB) $(NET_LIB) $(OSSL_LIB) $(CURL_LIB) \
                   $(ZLIB_LIB) $(PNG_LIB) $(JPEG_LIB) $(CJSON_LIB) $(EXPAT_LIB) $(LUA_LIB) $(FT_LIB) $(LEPT2D_LIB) $(TEXTLAYOUT_LIB) $(PDFOUT_LIB) $(OFFICE_LIB) $(SHEET_LIB) $(MAIL_LIB) $(PIM_LIB) $(PRINT_LIB) \
                   $(OGG_LIB) $(VORBIS_LIB) $(VORBISFILE_LIB) $(VORBISENC_LIB) $(AUDIODEC_LIB) \
                   $(SHARPYUV_LIB) $(WEBP_LIB) $(WEBPDEMUX_LIB) $(WEBPMUX_LIB) $(IMAGE_LIB) $(TCC_LIB) $(FFI_LIB) $(MONO_LIB) $(SDL_LIB) $(INTL_LIB) $(GL_LIB) $(GLU_LIB) $(DAV1D_LIB)

APP_STATIC_ELFS := $(foreach a,$(APPS),$(if $(APP_STATIC_$(a)),$(BUILD_DIR)/$(a).elf))
APP_DYN_ELFS    := $(filter-out $(APP_STATIC_ELFS),$(APP_ELFS))

# The same sources as POSIX_OBJS, built position-independent, in a tree of
# their own (apppic/): a shared library runs wherever ld.so puts it.
# (-fPIC comes after APP_CFLAGS' -fno-pic, and the last one wins.)
# posix/stack.asm and sigjmp.asm use no absolute addresses, so their one
# object serves both.
LIBC_PIC   := $(LIBC_SRC:%.c=$(BUILD_DIR)/apppic/%.o) $(BUILD_DIR)/app/posix/stack.asm.o \
              $(BUILD_DIR)/app/posix/sigjmp.asm.o $(NLPOSIX_PIC)
LIBGFX_PIC := $(LIBGFX_SRC:%.c=$(BUILD_DIR)/apppic/%.o)

$(BUILD_DIR)/apppic/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -fPIC -DRAT_SHARED_LIB -I$(BUILD_DIR)/$(dir $<) -c $< -o $@

# All of newlib goes in (--whole-archive): an app linked later may call any
# of it, and a static archive's members would otherwise only be taken when
# something in the library itself used them. newlib is built -fPIC
# (tools/build-newlib.sh). libgcc (PIC already) only for what libc needs.
# main and posix_stack_size stay undefined: the program has them.
#
# Whole archives hold members a static link never took, and they would not
# link: the POSIX layer has its own environ and rename(); libm.a repeats
# some of libc.a's helpers (frexp, isnan, ...); and some members need what
# LeptOS does not have (crt0's _init, regcomp, sigprocmask). Copies of the
# archives without those (tools/shlib-archives.sh, which says what it
# drops) give what a static link gives. Only the program's own main and
# posix_stack_size may stay undefined.
SHLIB_NEWLIB := $(BUILD_DIR)/shlib/libc.a $(BUILD_DIR)/shlib/libm.a
$(BUILD_DIR)/shlib/libc.a: $(NEWLIB_LIB)/libc.a $(NEWLIB_LIB)/libm.a $(LIBC_PIC) ../../tools/shlib-archives.sh
	AR=$(AR) NM=$(CROSS)nm sh ../../tools/shlib-archives.sh $(BUILD_DIR)/shlib \
	    "$(LIBC_PIC)" "$(NEWLIB_LIB)/libc.a $(NEWLIB_LIB)/libm.a" "$(LIBGCC)" "main posix_stack_size"
# (Written by the same command, after libc.a.)
$(BUILD_DIR)/shlib/libm.a: $(BUILD_DIR)/shlib/libc.a ;

$(LIBC_SO): $(LIBC_PIC) $(SHLIB_NEWLIB)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,c) -o $@ $(LIBC_PIC) \
	    --whole-archive $(SHLIB_NEWLIB) --no-whole-archive $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "main posix_stack_size"
	@echo "Built $@ (shared C library)"

# Linked against libc.so, so that it records it as needed (DT_NEEDED):
# ld.so then loads libc.so for any program that loads libgfx.so.
$(LIBGFX_SO): $(LIBGFX_PIC) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,gfx) -o $@ $(LIBGFX_PIC) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBC_SO)
	@echo "Built $@ (shared graphics library)"

# All of each archive (--whole-archive): an app may use any of Mbed TLS,
# not only what our layers call.
$(LIBTLS_SO): $(NET_LIB) $(OSSL_LIB) $(MBEDTLS_LIB) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,tls) -o $@ \
	    --whole-archive $(NET_LIB) $(OSSL_LIB) $(MBEDTLS_LIB) --no-whole-archive $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBC_SO)
	@echo "Built $@ (shared TLS library)"

$(LIBCURL_SO): $(CURL_LIB) $(LIBTLS_SO) $(LIBZ_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,curl) -o $@ \
	    --whole-archive $(CURL_LIB) --no-whole-archive $(LIBTLS_SO) $(LIBZ_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBTLS_SO) $(LIBZ_SO) $(LIBC_SO)
	@echo "Built $@ (shared libcurl)"

# The small third-party libraries, whole: an app may call any of them.
$(LIBZ_SO): $(ZLIB_LIB) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,z) -o $@ --whole-archive $< --no-whole-archive $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBC_SO)
	@echo "Built $@ (shared zlib)"

$(LIBPNG_SO): $(PNG_LIB) $(LIBZ_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,png) -o $@ --whole-archive $< --no-whole-archive \
	    $(LIBZ_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBZ_SO) $(LIBC_SO)
	@echo "Built $@ (shared libpng)"

$(LIBJPEG_SO): $(JPEG_LIB) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,jpeg) -o $@ --whole-archive $< --no-whole-archive $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBC_SO)
	@echo "Built $@ (shared libjpeg)"

$(LIBCJSON_SO): $(CJSON_LIB) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,cjson) -o $@ --whole-archive $< --no-whole-archive $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBC_SO)
	@echo "Built $@ (shared cJSON)"

$(LIBEXPAT_SO): $(EXPAT_LIB) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,expat) -o $@ --whole-archive $< --no-whole-archive $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBC_SO)
	@echo "Built $@ (shared expat)"

# Lua's whole C API: the core (lua_*), the auxiliary library (luaL_*) and
# the standard libraries (luaopen_*). Whole, like the others: an app
# embedding Lua may call any of it. Its math functions come from libc.so.
$(LIBLUA_SO): $(LUA_LIB) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,lua) -o $@ --whole-archive $< --no-whole-archive $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBC_SO)
	@echo "Built $@ (shared Lua)"

# FreeType reads compressed fonts with zlib and colour glyphs with libpng
# (lib/freetype/leptos_ftoption.h).
$(LIBFREETYPE_SO): $(FT_LIB) $(LIBPNG_SO) $(LIBZ_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,freetype) -o $@ --whole-archive $< --no-whole-archive \
	    $(LIBPNG_SO) $(LIBZ_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBPNG_SO) $(LIBZ_SO) $(LIBC_SO)
	@echo "Built $@ (shared FreeType)"

# Ours, for the office apps (docs/lept2d.md): drawing, and paragraphs on it.
$(LIBLEPT2D_SO): $(LEPT2D_LIB) $(LIBFREETYPE_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,lept2d) -o $@ --whole-archive $< --no-whole-archive \
	    $(LIBFREETYPE_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBFREETYPE_SO) $(LIBC_SO)
	@echo "Built $@ (shared 2D drawing)"

$(LIBTEXTLAYOUT_SO): $(TEXTLAYOUT_LIB) $(LIBLEPT2D_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,textlayout) -o $@ --whole-archive $< --no-whole-archive \
	    $(LIBLEPT2D_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBLEPT2D_SO) $(LIBC_SO)
	@echo "Built $@ (shared text layout)"

$(LIBPDFOUT_SO): $(PDFOUT_LIB) $(LIBLEPT2D_SO) $(LIBJPEG_SO) $(LIBZ_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,pdfout) -o $@ --whole-archive $< --no-whole-archive \
	    $(LIBLEPT2D_SO) $(LIBJPEG_SO) $(LIBZ_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBLEPT2D_SO) $(LIBJPEG_SO) $(LIBZ_SO) $(LIBC_SO)
	@echo "Built $@ (shared PDF writer)"

# Office documents (docs/office.md).
$(LIBOFFICE_SO): $(OFFICE_LIB) $(LIBTEXTLAYOUT_SO) $(LIBPDFOUT_SO) $(LIBLEPT2D_SO) $(LIBIMAGE_SO) $(LIBEXPAT_SO) $(LIBZ_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,office) -o $@ --whole-archive $< --no-whole-archive \
	    $(LIBTEXTLAYOUT_SO) $(LIBPDFOUT_SO) $(LIBLEPT2D_SO) $(LIBIMAGE_SO) $(LIBEXPAT_SO) $(LIBZ_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBTEXTLAYOUT_SO) $(LIBPDFOUT_SO) $(LIBLEPT2D_SO) $(LIBIMAGE_SO) $(LIBEXPAT_SO) $(LIBZ_SO) $(LIBC_SO)
	@echo "Built $@ (shared office documents)"

# Spreadsheets (docs/sheet.md).
$(LIBSHEET_SO): $(SHEET_LIB) $(LIBOFFICE_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,sheet) -o $@ --whole-archive $< --no-whole-archive \
	    -rpath-link $(BUILD_DIR) $(LIBOFFICE_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBOFFICE_SO) $(LIBC_SO)
	@echo "Built $@ (shared spreadsheets)"

# Mail (docs/mail.md).
$(LIBMAIL_SO): $(MAIL_LIB) $(LIBTLS_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,mail) -o $@ --whole-archive $< --no-whole-archive \
	    -rpath-link $(BUILD_DIR) $(LIBTLS_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBTLS_SO) $(LIBC_SO)
	@echo "Built $@ (shared mail)"

# Calendars and contacts (docs/pim.md).
$(LIBPIM_SO): $(PIM_LIB) $(LIBCURL_SO) $(LIBEXPAT_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,pim) -o $@ --whole-archive $< --no-whole-archive \
	    -rpath-link $(BUILD_DIR) $(LIBCURL_SO) $(LIBEXPAT_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBCURL_SO) $(LIBEXPAT_SO) $(LIBC_SO)
	@echo "Built $@ (shared calendars and contacts)"

# Printing (docs/printing.md).
$(LIBPRINT_SO): $(PRINT_LIB) $(LIBMGF_SO) $(LIBPDFOUT_SO) $(LIBLEPT2D_SO) $(LIBCURL_SO) $(LIBINTL_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,print) -o $@ --whole-archive $< --no-whole-archive \
	    -rpath-link $(BUILD_DIR) $(LIBMGF_SO) $(LIBPDFOUT_SO) $(LIBLEPT2D_SO) $(LIBCURL_SO) $(LIBINTL_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBMGF_SO) $(LIBPDFOUT_SO) $(LIBLEPT2D_SO) $(LIBCURL_SO) $(LIBINTL_SO) $(LIBC_SO)
	@echo "Built $@ (shared printing)"

# Ogg and Vorbis, as Xiph's own build splits them: the codec on the
# container, the file reader and the encoder's set-up each on the codec.
# The codec uses libm, which is in libc.so.
$(LIBOGG_SO): $(OGG_LIB) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,ogg) -o $@ --whole-archive $< --no-whole-archive $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBC_SO)
	@echo "Built $@ (shared libogg)"

$(LIBVORBIS_SO): $(VORBIS_LIB) $(LIBOGG_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,vorbis) -o $@ --whole-archive $< --no-whole-archive \
	    $(LIBOGG_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBOGG_SO) $(LIBC_SO)
	@echo "Built $@ (shared libvorbis)"

$(LIBVORBISFILE_SO): $(VORBISFILE_LIB) $(LIBVORBIS_SO) $(LIBOGG_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,vorbisfile) -o $@ --whole-archive $< --no-whole-archive \
	    $(LIBVORBIS_SO) $(LIBOGG_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBVORBIS_SO) $(LIBOGG_SO) $(LIBC_SO)
	@echo "Built $@ (shared libvorbisfile)"

$(LIBVORBISENC_SO): $(VORBISENC_LIB) $(LIBVORBIS_SO) $(LIBOGG_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,vorbisenc) -o $@ --whole-archive $< --no-whole-archive \
	    $(LIBVORBIS_SO) $(LIBOGG_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBVORBIS_SO) $(LIBOGG_SO) $(LIBC_SO)
	@echo "Built $@ (shared libvorbisenc)"

# Ours, with dr_mp3 and dr_flac inside; Vorbis through libvorbisfile.
$(LIBAUDIODEC_SO): $(AUDIODEC_LIB) $(LIBVORBISFILE_SO) $(LIBVORBIS_SO) $(LIBOGG_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,audiodec) -o $@ --whole-archive $< --no-whole-archive \
	    $(LIBVORBISFILE_SO) $(LIBVORBIS_SO) $(LIBOGG_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBVORBISFILE_SO) $(LIBVORBIS_SO) $(LIBOGG_SO) $(LIBC_SO)
	@echo "Built $@ (shared audio decoders)"

# WebP, as upstream's build splits it: the codec on sharpyuv, the
# container's reader and writer on the codec. libm is in libc.so.
$(LIBSHARPYUV_SO): $(SHARPYUV_LIB) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,sharpyuv) -o $@ --whole-archive $< --no-whole-archive $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBC_SO)
	@echo "Built $@ (shared sharpyuv)"

$(LIBWEBP_SO): $(WEBP_LIB) $(LIBSHARPYUV_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,webp) -o $@ --whole-archive $< --no-whole-archive \
	    $(LIBSHARPYUV_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBSHARPYUV_SO) $(LIBC_SO)
	@echo "Built $@ (shared libwebp)"

$(LIBWEBPDEMUX_SO): $(WEBPDEMUX_LIB) $(LIBWEBP_SO) $(LIBSHARPYUV_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,webpdemux) -o $@ --whole-archive $< --no-whole-archive \
	    $(LIBWEBP_SO) $(LIBSHARPYUV_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBWEBP_SO) $(LIBSHARPYUV_SO) $(LIBC_SO)
	@echo "Built $@ (shared libwebpdemux)"

$(LIBWEBPMUX_SO): $(WEBPMUX_LIB) $(LIBWEBP_SO) $(LIBSHARPYUV_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,webpmux) -o $@ --whole-archive $< --no-whole-archive \
	    $(LIBWEBP_SO) $(LIBSHARPYUV_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBWEBP_SO) $(LIBSHARPYUV_SO) $(LIBC_SO)
	@echo "Built $@ (shared libwebpmux)"

# Ours, with stb_image inside; WebP through libwebpdemux and libwebp; PNG
# written with libz.
$(LIBIMAGE_SO): $(IMAGE_LIB) $(LIBWEBPDEMUX_SO) $(LIBWEBP_SO) $(LIBSHARPYUV_SO) $(LIBZ_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,image) -o $@ --whole-archive $< --no-whole-archive \
	    $(LIBWEBPDEMUX_SO) $(LIBWEBP_SO) $(LIBSHARPYUV_SO) $(LIBZ_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBWEBPDEMUX_SO) $(LIBWEBP_SO) $(LIBSHARPYUV_SO) $(LIBZ_SO) $(LIBC_SO)
	@echo "Built $@ (shared image loader)"

# TinyCC: libm and libdl (dlopen, for tcc -run) are in libc.so.
$(LIBTCC_SO): $(TCC_LIB) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,tcc) -o $@ --whole-archive $< --no-whole-archive $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBC_SO)
	@echo "Built $@ (shared TinyCC)"

$(LIBFFI_SO): $(FFI_LIB) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,ffi) -o $@ --whole-archive $< --no-whole-archive $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBC_SO)
	@echo "Built $@ (shared libffi)"

$(LIBMONO_SO): $(MONO_LIB) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,monocypher) -o $@ --whole-archive $< --no-whole-archive $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBC_SO)
	@echo "Built $@ (shared Monocypher)"

# MGF: widgets on libgfx.so's windows and theme; images through libimage.so;
# a .ui form's text translated through libintl.so.
$(LIBMGF_SO): $(MGF_LIB) $(LIBIMAGE_SO) $(LIBGFX_SO) $(LIBINTL_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,mgf) -o $@ --whole-archive $< --no-whole-archive \
	    $(LIBIMAGE_SO) $(LIBGFX_SO) $(LIBINTL_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBIMAGE_SO) $(LIBGFX_SO) $(LIBINTL_SO) $(LIBC_SO)
	@echo "Built $@ (the Micro Graphical Framework)"

# libgame: a pack's achievements (JSON: libcjson.so), the unlock's toast
# (libgfx.so), its words (libintl.so).
$(LIBGAME_SO): $(GAME_LIB) $(LIBCJSON_SO) $(LIBGFX_SO) $(LIBINTL_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,game) -o $@ --whole-archive $< --no-whole-archive \
	    $(LIBCJSON_SO) $(LIBGFX_SO) $(LIBINTL_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBCJSON_SO) $(LIBGFX_SO) $(LIBINTL_SO) $(LIBC_SO)
	@echo "Built $@ (achievements, stats, saves)"

# libdaemon: a daemon's loop (docs/daemons.md); libc.so alone.
$(LIBDAEMON_SO): $(DAEMON_LIB) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,daemon) -o $@ --whole-archive $< --no-whole-archive $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBC_SO)
	@echo "Built $@ (a daemon's loop)"

# libsound: nodes in audiod's graph (docs/sound.md); libc.so alone.
$(LIBSOUND_SO): $(SOUND_LIB) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,sound) -o $@ --whole-archive $< --no-whole-archive $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBC_SO)
	@echo "Built $@ (software sound cards and effects)"

$(LIBINTL_SO): $(INTL_LIB) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,intl) -o $@ --whole-archive $< --no-whole-archive $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBC_SO)
	@echo "Built $@ (message translation)"

# A dynamically linked app: crt0_dyn (which hands posix_start_dyn the
# program's own constructor lists), the app's objects, its third-party
# archives (without those the shared libraries replace), then the shared
# libraries, each before the ones it needs (SHARED_LINK_ORDER).
# --as-needed: a library becomes a DT_NEEDED only if the app uses it, so a
# console app does not load libgfx.so (and an app using libcurl.so names
# only it: ld.so finds libtls.so and libz.so through libcurl.so's own
# NEEDED).
#
# -u main: only libc.so calls main, and ld takes nothing out of an archive
# for a shared library's sake, so an app whose main is in its own archive
# (links: liblinks.a) would otherwise lose it. (Second
# expansion, as for the static apps: the Makefile switches it on further
# down; here it is needed already.)
APP_CRT0_DYN := $(BUILD_DIR)/app/posix/crt0_dyn.asm.o

.SECONDEXPANSION:

dyn_archives = $(filter-out $(SHARED_ARCHIVES),$(APP_LIBS_$(1)) $(APP_LIBS))

$(APP_DYN_ELFS): $(BUILD_DIR)/%.elf: $(APP_CRT0_DYN) $$(APP_FIRST_$$*) $$(call app_objs,$$*) \
                                     $$(call dyn_archives,$$*) $(SHARED_LIBS)
	$(LD) $(DYN_LDFLAGS) --gc-sections -u main -o $@ $(APP_CRT0_DYN) $(APP_FIRST_$*) $(call app_objs,$*) \
	    --start-group $(call dyn_archives,$*) --end-group \
	    --as-needed $(SHARED_LINK_ORDER) --no-as-needed $(LIBGCC)
	@echo "Built $@ (POSIX app, dynamically linked)"

# SDL with our drivers: windows and sound through libgfx.so (lib/audio.c is
# in it), threads, dlopen and the rest through libc.so. OpenGL's libGL.so
# is dlopened when a program first asks for it, and libsound.so for the list of
# devices to record from.
$(LIBSDL2_SO): $(SDL_LIB) $(LIBGFX_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,SDL2) -o $@ --whole-archive $< --no-whole-archive 	    $(LIBGFX_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBGFX_SO) $(LIBC_SO)
	@echo "Built $@ (shared SDL 2)"

# Our OpenGL: libm (in libc.so) for the matrices, libgfx.so to show the
# picture in a window.
# -Bsymbolic-functions: its own calls stay inside, also when a program has a
# variable named as a GL function (for the pointer SDL_GL_GetProcAddress gives).
$(LIBGL_SO): $(GL_LIB) $(LIBGFX_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -Bsymbolic-functions -soname $(call shlib_soname,GL) -o $@ --whole-archive $< --no-whole-archive $(LIBGFX_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBGFX_SO) $(LIBC_SO)
	@echo "Built $@ (OpenGL 1.1)"

# GLU: everything it draws goes through libGL.so.
$(LIBGLU_SO): $(GLU_LIB) $(LIBGL_SO) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,GLU) -o $@ --whole-archive $< --no-whole-archive $(LIBGL_SO) $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBGL_SO) $(LIBC_SO)
	@echo "Built $@ (GLU)"

# dav1d: built -fvisibility=hidden, so only its API (DAV1D_API) is
# exported, as upstream's. Its x86 assembly must be position-independent
# (the TEXTREL check, as for FFmpeg's below).
$(LIBDAV1D_SO): $(DAV1D_LIB) $(LIBC_SO)
	$(LD) $(SO_LDFLAGS) -soname $(call shlib_soname,dav1d) -o $@ --whole-archive $< --no-whole-archive $(LIBC_SO) $(LIBGCC)
	@sh ../../tools/shlib-check.sh $@ "" $(LIBC_SO)
	@if readelf -d $@ | grep -q TEXTREL; then echo "$@: has text relocations" >&2; exit 1; fi
	@echo "Built $@ (dav1d)"

# FFmpeg's libraries: FFmpeg's make links them (mk/ffmpeg.mk), each
# against the ones it needs (configure's <lib>_deps, below) and libz.so.
# Here they are checked and copied beside the others: shlib-check makes
# sure nothing is left undefined, the TEXTREL check that the assembly is
# position-independent (ld.so does not patch code).
FF_DEPS_avutil     :=
FF_DEPS_swresample := avutil
FF_DEPS_swscale    := avutil
FF_DEPS_avcodec    := swresample avutil dav1d
FF_DEPS_avformat   := avcodec swresample avutil
FF_DEPS_avfilter   := swscale swresample avutil
FF_DEPS_avdevice   := avformat avcodec swresample avutil

ff_so_deps = $(foreach d,$(FF_DEPS_$(1)),$(BUILD_DIR)/lib$(d).so)

define FF_SO_RULE
$(call FF_OUT_SO,$(1)): $(FF_STAMP) ;
$(BUILD_DIR)/lib$(1).so: $(call FF_OUT_SO,$(1)) $(call ff_so_deps,$(1)) $(LIBZ_SO) $(LIBC_SO)
	@sh ../../tools/shlib-check.sh $$< "" $(call ff_so_deps,$(1)) $(LIBZ_SO) $(LIBC_SO)
	@if readelf -d $$< | grep -q TEXTREL; then echo "$$<: has text relocations" >&2; exit 1; fi
	cp $$< $$@
	@echo "Built $$@ (FFmpeg's lib$(1))"
endef
$(foreach n,$(FF_NAMES),$(eval $(call FF_SO_RULE,$(n))))
