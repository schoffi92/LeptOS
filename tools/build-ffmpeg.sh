#!/bin/sh
# tools/build-ffmpeg.sh - configure and build FFmpeg's libraries for LeptOS
# (docs/video.md), from third_party/ffmpeg, unmodified.
#
#   sh tools/build-ffmpeg.sh <ffmpeg source> <build dir>
#
# Run by src/user/mk/ffmpeg.mk, which sets the environment:
#
#   FF_CC        the C compiler (the build machine's gcc)
#   FF_CFLAGS    LeptOS's flags for a POSIX program's C (only LeptOS's
#                headers: our POSIX layer, newlib, gcc's own)
#   FF_LD        the linker (ld), FF_DYN_LDFLAGS its flags for a program,
#                FF_SO_LDFLAGS for a shared library
#   FF_CRT0      a dynamic program's start code (crt0_dyn)
#   FF_LIBDIR    where libc.so and the other LeptOS .so files are
#   FF_LIBGCC    libgcc.a
#   FF_NASM      nasm, for FFmpeg's x86 assembly
#   FF_PKGCONFIG the directory with dav1d.pc (mk/dav1d.mk) and, for
#                LeptOS, sdl2.pc (mk/ffmpeg.mk): pkg-config looks only
#                there, so nothing of the build machine's is found (its
#                own .pc files describe Linux libraries)
#   FF_JOBS      make -j (unset: the calling make's jobserver)
#
# With FF_HOST=1 (and FF_NASM, FF_PKGCONFIG) it builds instead the same
# FFmpeg, with the same components, for the build machine (Linux): only
# the ffmpeg program, statically linked, without zlib (Ubuntu's headers
# for it are not a build requirement). mk/media.mk makes the test clips'
# reference outputs with it, so LeptOS's results can be compared exactly.
#
# FFmpeg's own configure and Makefile do the work, as newlib's do in
# tools/build-newlib.sh: its lists of components and the headers it
# generates are too many to keep by hand. configure compiles and links
# small test programs to see what the system has; it compiles them with
# our flags and links them with leptos-ld (written below), as LeptOS
# programs against libc.so, so what it finds is what LeptOS has. Nothing
# runs here (a cross build).
#
# FFmpeg links its shared libraries itself (--enable-shared): its Makefile
# knows which objects each one takes (a shared library gets private copies
# of a few internal helpers; a static one does not), and links them as
# upstream does (-Bsymbolic, a version script exporting only the public
# names, the soname lib<x>.so.<major>). Its programs ffmpeg, ffprobe and
# ffplay (the player, on libSDL2.so) too, as LeptOS programs against those
# libraries.
#
# The result, in the build dir: lib*/lib*.so.<major> (src/user/mk/
# sharedlibs.mk checks them and copies them beside our others),
# ffmpeg_g, ffprobe_g, ffplay_g (the programs, with their symbols;
# mk/ffmpeg.mk copies them), config.h and the generated headers, and the
# public headers in staged/usr/include.
set -e

SRC=$(cd "$1" && pwd)
mkdir -p "$2"
OUT=$(cd "$2" && pwd)

# ---- the link wrapper ---------------------------------------------------
# configure links as "$ld $LDFLAGS -o test test.o -lm ...", and FFmpeg's
# Makefile its libraries as "$ld -shared ... -o lib.so objects -l...".
# Either as LeptOS does: a program gets crt0_dyn, a library nothing; then
# the objects, libc.so (as needed) and libgcc. gcc's options are dropped,
# -Wl,... is passed on, -lm/-lpthread/-ldl/-lrt are in libc.so already,
# and any other -lname is FFmpeg's own (its -L dirs are searched first)
# or a LeptOS .so (libz.so, ...).
[ -n "$FF_HOST" ] || cat > "$OUT/leptos-ld" <<EOF
#!/bin/sh
out=a.out
objs=
libs=
flags="$FF_DYN_LDFLAGS"
crt0=$FF_CRT0
while [ \$# -gt 0 ]; do
    case \$1 in
        -o) out=\$2; shift ;;
        -shared) flags="$FF_SO_LDFLAGS"; crt0= ;;
        -lm|-lpthread|-ldl|-lrt|-latomic) ;;
        -l*|-L*) libs="\$libs \$1" ;;
        -Wl,*) libs="\$libs \$(echo "\${1#-Wl,}" | tr , ' ')" ;;
        -*) ;;
        *) objs="\$objs \$1" ;;
    esac
    shift
done
exec $FF_LD \$flags -o "\$out" \$crt0 \$objs \$libs -L$FF_LIBDIR \\
    --as-needed $FF_LIBDIR/libc.so --no-as-needed $FF_LIBGCC
EOF
[ -n "$FF_HOST" ] || chmod +x "$OUT/leptos-ld"

# ---- what is built --------------------------------------------------------
# Decoding needs nothing GPL: an LGPL build (no --enable-gpl).
DECODERS="h264 hevc mpeg4 msmpeg4v1 msmpeg4v2 msmpeg4v3 mpeg1video mpeg2video h263 h263p flv
  vp8 vp9 wmv1 wmv2 wmv3 vc1 theora mjpeg png rawvideo ffv1
  aac aac_latm mp3 mp3float mp2 mp2float ac3 eac3 dca opus vorbis flac alac wmav1 wmav2
  pcm_s16le pcm_s16be pcm_s24le pcm_s24be pcm_s32le pcm_f32le pcm_f64le pcm_u8 pcm_alaw pcm_mulaw
  subrip ass ssa dvdsub pgssub dvbsub libdav1d"
ENCODERS="rawvideo wrapped_avframe pcm_s16le pcm_f32le flac aac mjpeg png mpeg4 ffv1"
DEMUXERS="matroska mov avi mpegts mpegps flv asf ogg wav flac mp3 aac ac3 eac3 dts
  h264 hevc m4v mpegvideo ivf obu image2 image_png_pipe srt ass rawvideo s16le"
MUXERS="framemd5 framecrc md5 crc null wav flac matroska webm mov mp4 ipod avi ogg adts nut image2 rawvideo s16le"
PARSERS="h264 hevc mpeg4video mpegvideo h263 vp8 vp9 vc1 mjpeg aac aac_latm mpegaudio ac3 dca
  opus vorbis flac dvdsub dvbsub png av1"
BSFS="h264_mp4toannexb hevc_mp4toannexb aac_adtstoasc vp9_superframe vp9_superframe_split
  extract_extradata null"
PROTOCOLS="file pipe tcp http"
FILTERS="buffer buffersink abuffer abuffersink format aformat scale aresample null anull copy
  trim atrim setpts asetpts hflip vflip transpose crop pad fps settb asettb split asplit
  volume apad anullsrc nullsrc"

list() {
    kind=$1
    shift
    for x in $*; do printf -- '--enable-%s=%s ' "$kind" "$x"; done
}

cd "$OUT"
# pkg-config sees only our .pc files.
PKG_CONFIG_LIBDIR=$FF_PKGCONFIG
export PKG_CONFIG_LIBDIR
unset PKG_CONFIG_PATH PKG_CONFIG_SYSROOT_DIR

# What both builds share: the components, threads, the assembly, AV1
# through dav1d.
# shellcheck disable=SC2046
set -- \
        --pkg-config=pkg-config --enable-libdav1d \
        --x86asmexe="$FF_NASM" --enable-x86asm \
        --disable-programs --enable-ffmpeg --disable-doc --disable-debug \
        --enable-pthreads --disable-w32threads --disable-os2threads \
        --disable-autodetect --enable-network \
        --disable-everything \
        --enable-avcodec --enable-avformat --enable-avfilter --enable-avdevice \
        --enable-swscale --enable-swresample \
        $(list decoder $DECODERS) $(list encoder $ENCODERS) \
        $(list demuxer $DEMUXERS) $(list muxer $MUXERS) \
        $(list parser $PARSERS) $(list bsf $BSFS) \
        $(list protocol $PROTOCOLS) $(list filter $FILTERS)

# Then each build's own (after the shared ones: configure takes the
# options in order, and --disable-programs would undo --enable-ffprobe).
# Only LeptOS's has SDL 2, and with it ffplay.
if [ -n "$FF_HOST" ]; then
    set -- "$@" --cc=gcc --enable-static --disable-shared --disable-zlib
else
    set -- "$@" --prefix=/usr --target-os=none --arch=x86_64 --enable-cross-compile \
        --cc="$FF_CC" --ld="$OUT/leptos-ld" --host-cc=gcc \
        --ar=ar --nm="nm -g" --ranlib=ranlib --strip=strip \
        --extra-cflags="$FF_CFLAGS" --enable-pic \
        --enable-shared --disable-static --enable-zlib --enable-ffprobe \
        --enable-sdl2 --enable-ffplay
fi

# configure runs again when anything it was given changes: its arguments,
# the link wrapper, FFmpeg's release, or the functions libc.so has (what
# its link tests find), or the .pc files. Compared by content: file times
# are not to be trusted across the WSL and Windows clocks.
{ printf '%s\n' "$@"; cat "$SRC/RELEASE" "$FF_PKGCONFIG"/*.pc
  if [ -z "$FF_HOST" ]; then
      cat leptos-ld
      nm -D --defined-only "$FF_LIBDIR/libc.so" | awk '{ print $3 }' | sort
  fi; } > configure.args.new
if [ ! -f ffbuild/config.mak ] || ! cmp -s configure.args.new configure.args; then
    rm -f configure.args
    "$SRC/configure" "$@" > configure.out 2>&1 || \
        { tail -30 configure.out; tail -40 ffbuild/config.log; exit 1; }
    mv configure.args.new configure.args
else
    rm -f configure.args.new
fi

# Run from our make, FFmpeg's shares its jobserver (no -j of its own,
# unless FF_JOBS says so) but not its command-line variables (BUILD_DIR,
# SYSROOT): MAKEFLAGS carries those after " -- ".
MAKEFLAGS=$(printf '%s' "${MAKEFLAGS:-}" | sed 's/ -- .*//; s/^-- .*//')
export MAKEFLAGS
unset MAKEOVERRIDES

# For LeptOS the libraries and the three programs, and the public headers
# as an installation has them (staged/usr/include/lib*/, the generated
# avconfig.h and ffversion.h too: mk/drive.mk puts them in /usr/include
# and the devkit); for the build machine the ffmpeg program, linked again
# each time (FFmpeg's make does not know that libdav1d.a may have changed).
if [ -n "$FF_HOST" ]; then
    rm -f ffmpeg ffmpeg_g
    make ${FF_JOBS:+-j"$FF_JOBS"} ffmpeg
else
    make ${FF_JOBS:+-j"$FF_JOBS"}
    rm -rf staged
    make install-headers DESTDIR="$OUT/staged" > /dev/null
fi
