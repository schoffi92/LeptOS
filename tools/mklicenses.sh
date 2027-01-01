#!/bin/sh
# tools/mklicenses.sh - the licence texts of other people's work in LeptOS,
# as the image has them in /usr/share/licenses and the devkit in licenses/
# (docs/licenses.md says what is what; mk/licenses.mk).
#
#   mklicenses.sh <out>      write <name>.txt for each work, and README
#   mklicenses.sh --names    only say which files that makes
#   mklicenses.sh --check    is every folder of third_party/ in the table?
#
# The table is below: `work` starts a file, `whole` adds a file of the
# repository to it, `part` the lines of one between two patterns (a licence
# that is only in a source file). A text that is not there stops the build.
set -e
cd "$(dirname "$0")/.."
T=third_party
N=$T/netsurf
mode=write out=
case ${1:-} in
    --names) mode=names ;;
    --check) mode=check ;;
    ''|-*) echo "usage: mklicenses.sh <out> | --names | --check" >&2; exit 2 ;;
    *) out=$1; rm -rf "$out"; mkdir -p "$out"; : > "$out/.index" ;;
esac
used=
fail() { echo "mklicenses: $1" >&2; exit 1; }

# work <name> <what> <licence> <where it is from> [note]
work() {
    name=$1
    case $mode in
        names) echo "$1.txt"; return ;;
        check) return ;;
    esac
    printf '%s\n    %s\n    %s.txt\n\n' "$2" "$3" "$1" >> "$out/.index"
    {
        printf '%s\nLicence: %s\nFrom: %s\n' "$2" "$3" "$4"
        [ -z "${5:-}" ] || printf '\n%s\n' "$5"
    } > "$out/$1.txt"
}
rule() { printf '\n----------------------------------------------------------------------\n%s\n\n' "$1" >> "$out/$name.txt"; }
whole() {
    used="$used $1"
    [ $mode = write ] || return 0
    [ -s "$1" ] || fail "$name: no $1"
    rule "$1"
    tr -d '\r' < "$1" >> "$out/$name.txt"
}
part() {
    used="$used $1"
    [ $mode = write ] || return 0
    tr -d '\r' < "$1" | sed -n "/$2/,/$3/p" > "$out/.part"
    [ "$(wc -l < "$out/.part")" -ge 5 ] || fail "$name: $1 has no lines from /$2/ to /$3/"
    rule "$1"
    cat "$out/.part" >> "$out/$name.txt"
}

SRC="https://github.com"

# GRUB is the build machine's (Debian): say which, and where its source is.
GRUB_VERSION=$(dpkg-query -W -f '${source:Version}' grub-pc-bin 2>/dev/null || true)
GRUB_SOURCE="https://ftp.gnu.org/gnu/grub/"
[ -z "$GRUB_VERSION" ] ||
    GRUB_SOURCE="https://snapshot.debian.org/package/grub2/$(echo "$GRUB_VERSION" | sed 's/+/%2B/g')/"
work grub "GNU GRUB 2, which starts LeptOS" "GPL-3.0-or-later" "https://www.gnu.org/software/grub/" \
     "Debian's GRUB${GRUB_VERSION:+, version $GRUB_VERSION}, unmodified. Its complete source code, free of charge:
$GRUB_SOURCE"
whole $T/newlib/COPYING3
work gcc-runtime "libgcc, small parts of it in libc.so and programs" "GPL-3.0-or-later with the GCC Runtime Library Exception" "https://gcc.gnu.org"
whole src/licenses/gcc-runtime-exception.txt
whole $T/newlib/COPYING3

work doom "The Doom engine (doomgeneric)" "GPL-2.0-or-later" "$SRC/ozkl/doomgeneric"
whole $T/doom/LICENSE
work timgm6mb "The TimGM6mb SoundFont (Doom's music)" "GPL-2.0" "https://deb.debian.org/debian/pool/main/t/timgm6mb-soundfont/"
whole $T/timgm6mb/copyright
whole $T/timgm6mb/COPYING
work tinysoundfont "TinySoundFont (in Doom)" "MIT" "$SRC/schellingb/TinySoundFont"
part $T/tsf/tsf.h '^   LICENSE (MIT)' '^\*\/'
work links "The Links web browser" "GPL-2.0, may be linked with OpenSSL" "http://links.twibright.com"
whole $T/links/COPYING
work netsurf "The NetSurf web browser" "GPL-2.0, may be linked with OpenSSL" "https://www.netsurf-browser.org"
whole $N/netsurf/COPYING
work netsurf-libs "NetSurf's libraries" "MIT; the public suffix list MPL-2.0; libutf8proc also the Unicode licence" "https://www.netsurf-browser.org" \
     "libnspsl's table is made from Mozilla's public suffix list, https://publicsuffix.org (MPL-2.0, below)."
for l in libwapcaplet libparserutils libhubbub libdom libcss libnsutils libnspsl libnsgif libnsbmp libnsfb; do
    whole $N/$l/COPYING
done
whole $N/libutf8proc/LICENSE.md
whole src/licenses/MPL-2.0.txt

work libgit2 "libgit2 (git), with xdiff, PCRE2 and llhttp" "GPL-2.0 with a linking exception; xdiff LGPL-2.1-or-later; PCRE2 BSD-3-Clause; llhttp MIT" "$SRC/libgit2/libgit2"
whole $T/libgit2/COPYING
whole $T/libgit2/deps/pcre2/LICENCE.md
whole $T/libgit2/deps/llhttp/LICENSE-MIT
whole $T/ffmpeg/COPYING.LGPLv2.1
work ffmpeg "FFmpeg (libav*, libsw*, ffmpeg, ffprobe, ffplay)" "LGPL-2.1-or-later" "https://ffmpeg.org" \
     "Built without its GPL parts. Parts of it are based on the work of the Independent JPEG Group."
whole $T/ffmpeg/LICENSE.md
whole $T/ffmpeg/COPYING.LGPLv2.1
work tinycc "TinyCC (tcc, libtcc.so)" "LGPL-2.1" "https://repo.or.cz/tinycc.git"
whole $T/tinycc/COPYING
whole $T/tinycc/RELICENSING

work newlib "newlib, the C library (libc.so)" "BSD- and MIT-style, several" "https://sourceware.org/newlib/"
whole $T/newlib/COPYING.NEWLIB
work lua "Lua" "MIT" "https://www.lua.org"
part $T/lua/lua.h '^\* Copyright (C)' '^\*\*\*\*'
work cjson "cJSON" "MIT" "$SRC/DaveGamble/cJSON"
whole $T/cJSON/LICENSE
work expat "expat" "MIT" "$SRC/libexpat/libexpat"
whole $T/expat/COPYING
work miniz "miniz" "MIT" "$SRC/richgel999/miniz"
whole $T/miniz/LICENSE
work zlib "zlib" "zlib" "https://zlib.net"
whole $T/zlib/LICENSE
work bzip2 "libbz2 (bzip2, tar)" "bzip2 (BSD-style)" "https://sourceware.org/bzip2/"
whole $T/bzip2/LICENSE
work xz-embedded "XZ Embedded (xz, tar)" "0BSD" "$SRC/tukaani-project/xz-embedded"
whole $T/xz-embedded/COPYING
work mbedtls "Mbed TLS (libtls.so)" "Apache-2.0 or GPL-2.0-or-later" "$SRC/Mbed-TLS/mbedtls" \
     "Links and NetSurf, which are GPL-2.0, use it under GPL-2.0-or-later."
whole $T/mbedtls/LICENSE
work monocypher "Monocypher" "BSD-2-Clause or CC0-1.0" "https://monocypher.org"
whole $T/monocypher/LICENCE.md
work curl "libcurl" "curl (MIT-style)" "https://curl.se"
whole $T/curl/COPYING
work libpng "libpng" "PNG Reference Library License 2" "http://www.libpng.org"
whole $T/libpng/LICENSE
work libjpeg "libjpeg" "IJG" "https://www.ijg.org" \
     "This software is based in part on the work of the Independent JPEG Group."
whole $T/libjpeg/README
work libwebp "libwebp" "BSD-3-Clause, with a patent grant" "https://chromium.googlesource.com/webm/libwebp"
whole $T/libwebp/COPYING
whole $T/libwebp/PATENTS
work stb "stb_image and stb_truetype" "MIT or public domain" "$SRC/nothings/stb"
part $T/stb/stb_image.h '^This software is available under 2' '^\*\/'
part $T/stb/stb_truetype.h '^This software is available under 2' '^\*\/'
work freetype "FreeType" "the FreeType License, or GPL-2.0" "https://freetype.org" \
     "Portions of this software are copyright (C) 2026 The FreeType Project (https://freetype.org). All rights reserved. NetSurf, which is GPL-2.0, uses it under GPL-2.0."
whole $T/freetype/LICENSE.TXT
whole $T/freetype/docs/FTL.TXT
whole $T/freetype/docs/GPLv2.TXT
work sdl2 "SDL 2" "zlib" "https://libsdl.org"
whole $T/SDL2/LICENSE.txt
work xiph "libogg and libvorbis" "BSD-3-Clause" "https://xiph.org"
whole $T/libogg/COPYING
whole $T/libvorbis/COPYING
work dr_libs "dr_mp3 and dr_flac (libaudiodec.so)" "public domain or MIT-0" "$SRC/mackron/dr_libs"
part $T/dr_libs/dr_mp3.h '^This software is available as a choice' '^\*\/'
part $T/dr_libs/dr_flac.h '^This software is available as a choice' '^\*\/'
work dav1d "dav1d" "BSD-2-Clause" "https://code.videolan.org/videolan/dav1d"
whole $T/dav1d/COPYING
whole $T/dav1d/doc/PATENTS
work libffi "libffi" "MIT" "$SRC/libffi/libffi"
whole $T/libffi/LICENSE
work fatfs "FatFs (fatfs, mkfs.fat)" "FatFs (BSD-style)" "http://elm-chan.org/fsw/ff/"
whole $T/fatfs/LICENSE.txt
work awk "The One True AWK (awk)" "Lucent (MIT-style)" "$SRC/onetrueawk/awk"
whole $T/awk/LICENSE
work gl-headers "The OpenGL and GLU headers, from Mesa and Khronos" "MIT; glu.h SGI Free Software License B 2.0" "https://gitlab.freedesktop.org/mesa" \
     "glext.h: Copyright 2013-2020 The Khronos Group Inc., the same MIT licence."
part $T/glheaders/GL/gl.h '^ \* Mesa 3-D' '^ \*\/'
part $T/glheaders/KHR/khrplatform.h '^\*\* Copyright' '^\*\/'
part $T/glheaders/GL/glu.h '^ \* SGI FREE' '^ \*\/'

work dejavu "The DejaVu fonts" "Bitstream Vera; the changes public domain" "https://dejavu-fonts.github.io"
whole $T/dejavu/LICENSE
work liberation-fonts "The Liberation fonts, in the Documents, Spreadsheet and Mail packs" "SIL Open Font License 1.1" "$SRC/liberationfonts/liberation-fonts"
whole $T/fonts/liberation/LICENSE
work carlito "Carlito, a font in the Documents and Spreadsheet packs" "SIL Open Font License 1.1" "$SRC/google/fonts"
whole $T/fonts/carlito/OFL.txt
work caladea "Caladea, a font in the Documents pack" "SIL Open Font License 1.1" "$SRC/huertatipografica/Caladea"
whole $T/fonts/caladea/OFL.txt
work racing-sans-one "Racing Sans One, LeptOS GP's font" "SIL Open Font License 1.1" "https://github.com/google/fonts"
whole src/packs/leptgp/OFL.txt
work ca-certificates "Mozilla's root certificates" "MPL-2.0" "https://curl.se/docs/caextract.html"
whole src/licenses/MPL-2.0.txt
work hyphenation "Hyphenation patterns (the EPUB reader)" "English: free, notice kept; Hungarian: MPL-1.1; German: MIT" "$SRC/hyphenation/tex-hyphen"
whole $T/hyph-utf8/README.md
whole src/licenses/MPL-1.1.txt
work mingw-w64 "MinGW-w64's runtime, in the devkit's Windows simulator only" "ZPL-2.1, MIT, BSD and public domain, by file" "https://www.mingw-w64.org"
whole src/licenses/mingw-w64.txt

if [ $mode = check ]; then
    # nasm: a build tool, nothing of it on LeptOS or in the devkit. cacert:
    # its licence is the MPL, above. patches, downloads: fetch.py's.
    bad=0
    for d in $T/*/ $N/*/; do
        d=${d%/}
        case $d in $T/nasm|$T/cacert|$T/patches|$T/downloads|$N) continue ;; esac
        case "$used" in *" $d/"*) ;; *) echo "mklicenses: $d is not in the table" >&2; bad=1 ;; esac
        grep -q "$(basename "$d")" docs/licenses.md || { echo "mklicenses: $d is not in docs/licenses.md" >&2; bad=1; }
    done
    exit $bad
fi
if [ $mode = names ]; then
    [ ! -f LICENSE ] || echo LeptOS.txt
    echo README
    exit 0
fi
{
    echo "LeptOS has other people's work in it. Each is listed here with its"
    echo "licence and the file in this folder with the full text."
    echo
    [ ! -f LICENSE ] || { tr -d '\r' < LICENSE > "$out/LeptOS.txt"
        printf 'LeptOS itself\n    LeptOS.txt\n\n'; }
    cat "$out/.index"
} > "$out/README"
rm -f "$out/.index" "$out/.part"
