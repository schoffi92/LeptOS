# mk/libversions.mk - the shared libraries' versions (docs/shared_libraries.md).
# Included by the top Makefile (mk/drive.mk: the names in /lib) and by
# src/user/Makefile (mk/sharedlibs.mk: the soname each library records).
#
# Each library has two numbers:
#
#   ABI      its interface generation. A program records lib<x>.so.<ABI>
#            (the soname) as what it needs. Raise it only when old
#            programs would break: a function removed or changed, a public
#            structure or variable of another size. The new library then
#            installs beside the old one, and old programs keep theirs.
#   VERSION  the release, <ABI>.<minor>.<patch>: the file's name. A
#            compatible change (a fix, an added function) raises minor or
#            patch; the soname link moves to the new file.
#
# In /lib (mk/drive.mk):
#
#   libz.so.1.4.0                   the library
#   libz.so.1    -> libz.so.1.4.0   the soname: what programs load
#   libz.so      -> libz.so.1       the plain name
#
# Ours start at 1.0.0. The third-party ones keep the ABI number they have
# upstream (and on Linux), with their release in the rest; when updating
# one in third_party/, update it here too.

SHLIB_NAMES := c gfx mgf game daemon sound tls curl z png jpeg cjson expat lua freetype lept2d textlayout pdfout office sheet mail pim print ogg vorbis vorbisfile vorbisenc audiodec sharpyuv webp webpdemux webpmux image tcc ffi monocypher SDL2 intl GL GLU \
               dav1d avutil swresample swscale avcodec avformat avfilter avdevice

# The order a program is linked with them: each before the ones it needs
# (src/user/mk/sharedlibs.mk, and the devkit's leptos-cc).
SHLIB_LINK_ORDER := avdevice avfilter avformat avcodec swscale swresample avutil dav1d \
                    SDL2 GLU GL print pim curl mail sheet office pdfout textlayout lept2d freetype png tcc ffi monocypher mgf game daemon sound image webpdemux webpmux webp sharpyuv \
                    audiodec vorbisfile vorbisenc vorbis ogg tls jpeg z cjson expat lua gfx intl c

SHLIB_ABI_c      := 2
SHLIB_VERSION_c  := 2.7.0        # newlib + the POSIX layer (ours); 2: the ext2 file protocol (struct fs_stat, struct dirent grew); 2.1: pipes between processes, regex, fnmatch, glob; 2.2: waitpid WNOHANG and any child, #! scripts; 2.3: our getopt (a lone - is an operand); 2.4: popen, pclose, system; 2.5: read and write return a ssize_t (a program built for that takes 2.4's -1 for 4294967295); 2.6: gethostname; 2.7: posix_sudo_run_as
SHLIB_ABI_gfx    := 2
SHLIB_VERSION_gfx := 2.10.0      # ours; 2: struct gfx_font's bigger glyph pool; 2.1: gfx_open_resizable_at; 2.2: gfx_handle_message; 2.3: gfx_screenshot; 2.4: gfx_idle_ms; 2.5: gfx_notify, gfx_open_toast; 2.6: gfx_capture_pointer, gfx_warp_pointer, mouse dx/dy; 2.7: the clipboard (clip.h); 2.8: gfx_set_title; 2.9: gfx_open_modal; 2.10: gfx_scale, gfx_fit
SHLIB_ABI_mgf    := 1
SHLIB_VERSION_mgf := 1.2.0       # ours: the Micro Graphical Framework (lib/mgf/mgf.h); 1.1: mgf_stream; 1.2: mgf_lineedit_set_room
SHLIB_ABI_game   := 1
SHLIB_VERSION_game := 1.0.0      # ours: libgame, achievements, stats, saves (lib/game/lgame.h)
SHLIB_ABI_daemon := 1
SHLIB_VERSION_daemon := 1.0.0    # ours: libdaemon, a daemon's loop and the daemon manager's events (lib/daemon/ldaemon.h)
SHLIB_ABI_sound  := 1
SHLIB_VERSION_sound := 1.1.0     # ours: libsound, nodes in the audio graph (lib/sound/lsound.h)
SHLIB_ABI_tls    := 1
SHLIB_VERSION_tls := 1.0.0       # ours: our TLS and HTTP layers, Mbed TLS 4.1.2 inside
SHLIB_ABI_curl   := 4
SHLIB_VERSION_curl := 4.8.24     # curl 8.24.0; libcurl's ABI has been 4 since 2006
SHLIB_ABI_z      := 1
SHLIB_VERSION_z  := 1.4.0        # zlib 1.4
SHLIB_ABI_png    := 16
SHLIB_VERSION_png := 16.59.0     # libpng 1.6.59: the libpng16 ABI, as on Linux
SHLIB_ABI_jpeg   := 9
SHLIB_VERSION_jpeg := 9.6.0      # IJG libjpeg 9f (f = 6), as on Linux
SHLIB_ABI_cjson  := 1
SHLIB_VERSION_cjson := 1.7.19    # cJSON 1.7.19
SHLIB_ABI_expat  := 1
SHLIB_VERSION_expat := 1.14.0    # expat 2.11.0 (libtool 15:0:14)
SHLIB_ABI_lua    := 5.5
SHLIB_VERSION_lua := 5.5.1       # Lua 5.5.1: its C API changes between 5.x versions, as on Arch Linux
SHLIB_ABI_freetype := 6
SHLIB_VERSION_freetype := 6.20.7 # FreeType 2.15.0: libtool 26.7.20 (docs/VERSIONS.TXT), as on Linux
# Xiph's: from the libtool numbers in their configure.ac, as on Linux.
SHLIB_ABI_ogg    := 0
SHLIB_VERSION_ogg := 0.8.6       # libogg 1.3.6 (libtool 8:6:8)
SHLIB_ABI_vorbis := 0
SHLIB_VERSION_vorbis := 0.4.9    # libvorbis 1.3.7 (4:9:4)
SHLIB_ABI_vorbisfile := 3
SHLIB_VERSION_vorbisfile := 3.3.8 # libvorbis 1.3.7 (6:8:3)
SHLIB_ABI_vorbisenc := 2
SHLIB_VERSION_vorbisenc := 2.0.12 # libvorbis 1.3.7 (2:12:0)
SHLIB_ABI_audiodec := 1
SHLIB_VERSION_audiodec := 1.1.0  # ours: lib/audiodec.h (1.1: audiodec_open_callbacks)
# libwebp 1.6.0's: from the libtool numbers in its Makefile.am files, as on Linux.
SHLIB_ABI_sharpyuv := 0
SHLIB_VERSION_sharpyuv := 0.1.2  # libtool 1:2:1
SHLIB_ABI_webp   := 7
SHLIB_VERSION_webp := 7.2.0      # 9:0:2
SHLIB_ABI_webpdemux := 2
SHLIB_VERSION_webpdemux := 2.0.17 # 2:17:0
SHLIB_ABI_webpmux := 3
SHLIB_VERSION_webpmux := 3.1.2   # 4:2:1
SHLIB_ABI_lept2d  := 1
SHLIB_VERSION_lept2d := 1.0.0    # ours: lib/lept2d/lept2d.h
SHLIB_ABI_textlayout  := 1
SHLIB_VERSION_textlayout := 1.0.0        # ours: lib/textlayout/textlayout.h
SHLIB_ABI_pdfout  := 1
SHLIB_VERSION_pdfout := 1.0.0    # ours: lib/pdfout/pdfout.h
SHLIB_ABI_office  := 1
SHLIB_VERSION_office := 1.0.0    # ours: lib/office/doc.h, officefile.h
SHLIB_ABI_sheet   := 1
SHLIB_ABI_mail    := 1
SHLIB_VERSION_sheet  := 1.0.0    # ours: lib/sheet/sheet.h
SHLIB_VERSION_mail   := 1.0.0    # ours: lib/mail/mail.h
SHLIB_ABI_pim     := 1
SHLIB_VERSION_pim    := 1.0.0    # ours: lib/pim/pim.h
SHLIB_ABI_print   := 1
SHLIB_VERSION_print  := 1.0.0    # ours: lib/print/print.h
SHLIB_ABI_image  := 1
SHLIB_VERSION_image := 1.1.0     # ours: lib/image.h; 1.1: image_save_png
# TinyCC's libtcc has no soname upstream; ours carries its release.
SHLIB_ABI_tcc    := 0
SHLIB_VERSION_tcc := 0.9.28      # TinyCC 0.9.28rc (mob)
# libffi 3.8.3's: from its libtool-version, 13:3:5, as on Linux.
SHLIB_ABI_ffi    := 8
SHLIB_VERSION_ffi := 8.5.3       # 13:3:5
# Monocypher's own makefile: SONAME libmonocypher.so.4.
SHLIB_ABI_monocypher := 4
SHLIB_VERSION_monocypher := 4.0.3
SHLIB_ABI_intl   := 1
SHLIB_VERSION_intl := 1.1.0      # ours: gettext-compatible message translation (lib/intl.c); 1.1: numbers, sizes, dates (lib/intlfmt.c)
# SDL 2.32.10: ABI 0, and the version Linux gives it (0.3200.10). Linux
# names it libSDL2-2.0.so.0; here it is libSDL2.so.0, as -lSDL2 finds it.
SHLIB_ABI_SDL2   := 0
SHLIB_VERSION_SDL2 := 0.3200.10
# Ours, as on Linux: libGL.so.1 (OpenGL 1.1, lib/gl).
SHLIB_ABI_GL     := 1
SHLIB_VERSION_GL := 1.1.0       # 1.1: lglSetThreads; point parameters, compiled vertex arrays, generated mipmaps
# Ours, as on Linux: libGLU.so.1 (GLU 1.3 without tessellator and NURBS, lib/glu).
SHLIB_ABI_GLU     := 1
SHLIB_VERSION_GLU := 1.0.0
# FFmpeg 9.1's: the major number of each library's version.h is its ABI,
# as on Linux (libavcodec.so.63); the file is <major>.<minor>.<micro>.
SHLIB_ABI_avutil     := 61
SHLIB_VERSION_avutil := 61.19.100
SHLIB_ABI_swresample := 7
SHLIB_VERSION_swresample := 7.6.100
SHLIB_ABI_swscale    := 10
SHLIB_VERSION_swscale := 10.5.100
SHLIB_ABI_avcodec    := 63
SHLIB_VERSION_avcodec := 63.24.100
SHLIB_ABI_avformat   := 63
SHLIB_VERSION_avformat := 63.16.100
SHLIB_ABI_avfilter   := 12
SHLIB_VERSION_avfilter := 12.8.100
SHLIB_ABI_avdevice   := 63
SHLIB_VERSION_avdevice := 63.5.100

# dav1d 1.5.5: as upstream (meson), the API version of include/dav1d/version.h
# (DAV1D_API_VERSION_MAJOR.MINOR.PATCH): libdav1d.so.7.0.0.
SHLIB_ABI_dav1d      := 7
SHLIB_VERSION_dav1d  := 7.0.0

# lib<x>.so.<ABI> and lib<x>.so.<VERSION>, for a name from SHLIB_NAMES.
shlib_soname = lib$(1).so.$(strip $(SHLIB_ABI_$(1)))
shlib_file   = lib$(1).so.$(strip $(SHLIB_VERSION_$(1)))

# A version must start with its ABI number: the file's name extends the
# soname, as the links assume.
$(foreach x,$(SHLIB_NAMES),$(if $(filter $(strip $(SHLIB_ABI_$(x))).%,$(strip $(SHLIB_VERSION_$(x)))),,\
    $(error mk/libversions.mk: lib$(x): version $(strip $(SHLIB_VERSION_$(x))) does not start with ABI $(strip $(SHLIB_ABI_$(x))))))
