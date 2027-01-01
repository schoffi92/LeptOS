#!/bin/sh
# tools/mkpc.sh - pkg-config files for the devkit (tools/mkdevkit.sh) and for
# LeptOS itself (mk/drive.mk):
#
#   mkpc.sh <devkit>
#   mkpc.sh --system <devroot>
#
# writes <devkit>/lib/pkgconfig/<name>.pc for each shared library, by the
# name it has on Linux (zlib, libpng, sdl2, freetype2, libavcodec, ...), so
# a build that asks pkg-config for one finds it unchanged. prefix is
# ${pcfiledir}/../..: the devkit works wherever it is unpacked. With
# --system they go to <devroot>/usr/lib/pkgconfig and name LeptOS's own
# folders, /usr/include and /lib, for its /bin/pkg-config.
#
# The versions are the libraries' own (third_party/README.md); FFmpeg's are
# read from its headers. Update the table with an upgrade.
set -e
if [ "$1" = --system ]; then
    DK=$2/usr
    PREFIX=/usr LIBDIR=/lib
else
    DK=$1
    PREFIX='${pcfiledir}/../..' LIBDIR='${prefix}/lib'
fi
PC=$DK/lib/pkgconfig
mkdir -p "$PC"

# FFmpeg's libraries' versions, from <lib>/version.h and version_major.h.
ffver() {
    up=$(echo "$1" | tr a-z A-Z)
    f=$(cat "$DK/include/$1"/version*.h)
    maj=$(echo "$f" | sed -n "s/^#define ${up}_VERSION_MAJOR *\([0-9]*\).*/\1/p")
    min=$(echo "$f" | sed -n "s/^#define ${up}_VERSION_MINOR *\([0-9]*\).*/\1/p")
    mic=$(echo "$f" | sed -n "s/^#define ${up}_VERSION_MICRO *\([0-9]*\).*/\1/p")
    echo "$maj.$min.$mic"
}

# name|library|version|description|extra cflags|requires
{
cat <<'EOF'
leptos-gfx|gfx|2.8.0|LeptOS windows, drawing, input and fonts (gfx.h; lept/*.h)||
leptos-mgf|mgf|1.0.0|LeptOS MGF, the Micro Graphical Framework: widgets (mgf.h)||leptos-gfx
leptos-game|game|1.0.0|LeptOS libgame: achievements, stats, saves, time played (lgame.h)||
leptos-daemon|daemon|1.0.0|LeptOS libdaemon: a daemon's loop and the daemon manager's events (ldaemon.h)||
leptos-sound|sound|1.0.0|LeptOS libsound: software sound cards, effects and recorders (lsound.h)||
leptos-image|image|1.1.0|LeptOS image loading (image.h)||leptos-gfx
leptos-lept2d|lept2d|1.0.0|LeptOS 2D vector drawing (lept2d.h)||
leptos-textlayout|textlayout|1.0.0|LeptOS paragraphs set into lines (textlayout.h)||leptos-lept2d
leptos-pdfout|pdfout|1.0.0|LeptOS PDF writing (pdfout.h)||leptos-lept2d
leptos-office|office|1.0.0|LeptOS office documents: DOCX, ODT (doc.h, officefile.h)||leptos-textlayout
leptos-sheet|sheet|1.0.0|LeptOS spreadsheets: cells, formulas, XLSX, ODS, CSV (sheet.h)||leptos-office
leptos-mail|mail|1.0.0|LeptOS mail: messages, IMAP, SMTP (mail.h)||leptos-tls
leptos-pim|pim|1.0.0|LeptOS calendars and contacts: iCalendar, vCard, CalDAV (pim.h)||libcurl expat
leptos-print|print|1.0.0|LeptOS printing: printers, jobs, the print dialog (print.h)||leptos-mgf leptos-pdfout libcurl
leptos-audiodec|audiodec|1.1.0|LeptOS sound file decoding (audiodec.h)||
leptos-tls|tls|1.0.0|LeptOS TLS and HTTP (lept/tls.h, lept/httpc.h), Mbed TLS 4.1.2 inside||
leptos-intl|intl|1.1.0|gettext-compatible translations (libintl.h)||
openssl|tls|3.0.0|The OpenSSL API subset in libtls.so (openssl/*.h)||
libssl|tls|3.0.0|The OpenSSL API subset in libtls.so (openssl/ssl.h)||
libcrypto|tls|3.0.0|The OpenSSL API subset in libtls.so (openssl/crypto.h)||
libcurl|curl|8.24.0|Library to transfer files with URLs||
zlib|z|1.4|zlib compression library||
libpng|png|1.6.59|Loads and saves PNG files||zlib
libpng16|png|1.6.59|Loads and saves PNG files||zlib
libjpeg|jpeg|9.6.0|IJG libjpeg 9f||
libcjson|cjson|1.7.19|Ultralightweight JSON parser in ANSI C||
expat|expat|2.11.0|expat XML parser||
lua|lua|5.5.1|The Lua 5.5 C API||
lua5.5|lua|5.5.1|The Lua 5.5 C API||
freetype2|freetype|26.7.20|A free, high-quality, and portable font engine (FreeType 2.15.0)|-I${includedir}/freetype2|
ogg|ogg|1.3.6|ogg is a library for manipulating ogg bitstreams||
vorbis|vorbis|1.3.7|vorbis is the primary Ogg Vorbis library||ogg
vorbisfile|vorbisfile|1.3.7|vorbisfile is a library that provides a convenient high-level API for decoding and basic manipulation of all Vorbis I audio streams||vorbis
vorbisenc|vorbisenc|1.3.7|vorbisenc is a library that provides a convenient API for setting up an encoding environment using libvorbis||vorbis
libsharpyuv|sharpyuv|1.6.0|Library for sharp RGB to YUV conversion|-I${includedir}/webp|
libwebp|webp|1.6.0|Library for the WebP graphics format||libsharpyuv
libwebpdemux|webpdemux|1.6.0|Library for parsing the WebP graphics format container||libwebp
libwebpmux|webpmux|1.6.0|Library for manipulating the WebP graphics format container||libwebp
libtcc|tcc|0.9.28|TinyCC as a library: compile C in memory (libtcc.h)||
libffi|ffi|3.8.3|Library supporting Foreign Function Interfaces||
monocypher|monocypher|4.0.3|An easy to use, easy to deploy crypto library||
sdl2|SDL2|2.32.10|Simple DirectMedia Layer is a cross-platform multimedia library designed to provide low level access to audio, keyboard, mouse, joystick, 3D hardware via OpenGL, and 2D video framebuffer|-I${includedir}/SDL2 -D_REENTRANT|
gl|GL|1.1.0|LeptOS's OpenGL 1.1 (software)||
glu|GLU|1.3.0|The OpenGL utility library||gl
dav1d|dav1d|1.5.5|AV1 decoding library||
EOF
for l in avutil swresample swscale avcodec avformat avfilter avdevice; do
    case $l in
        avutil) r= ;; swresample|swscale) r=libavutil ;; avcodec) r="libswresample libavutil" ;;
        avformat) r=libavcodec ;; avfilter) r="libswscale libavformat" ;; avdevice) r=libavfilter ;;
    esac
    echo "lib$l|$l|$(ffver lib$l)|FFmpeg's lib$l||$r"
done
} | while IFS='|' read -r name lib ver desc cflags req; do
    {
        echo "prefix=$PREFIX"
        echo 'includedir=${prefix}/include'
        echo "libdir=$LIBDIR"
        echo
        echo "Name: $name"
        echo "Description: $desc"
        echo "Version: $ver"
        [ -n "$req" ] && echo "Requires: $req"
        echo "Cflags: -I\${includedir} $cflags" | sed 's/ *$//'
        echo "Libs: -L\${libdir} -l$lib"
    } > "$PC/$name.pc"
done
echo "Wrote $(ls "$PC" | wc -l) pkg-config files in $PC"
