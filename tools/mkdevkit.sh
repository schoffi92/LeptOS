#!/bin/sh
# tools/mkdevkit.sh - put the devkit together (make devkit, mk/devkit.mk).
#
#   mkdevkit.sh <out> <devroot> <stripped dir> <mkpack> <packkey> <version> "<link order>" "<libraries>"
#
# <out> is made afresh: the headers and start files of the devroot (what
# /bin/tcc compiles with, mk/drive.mk), the stripped shared libraries as
# lib<x>.so, the host tools, and src/devkit's scripts, documents and
# templates, with the system's own documents and their HTML.
#
#   mkdevkit.sh --copy <made devkit> <out>
#
# copies a devkit made so to <out> (make devkit: the build tree's to the
# checkout). It replaces what the devkit there before had at its top
# (.devkit lists it) and leaves everything else: projects made in there.
#
#   mkdevkit.sh --sim <made devkit> <host>=<sim build dir>...
#
# puts the simulator (src/sim, docs/simulator.md) in <made devkit>/sim/<host>
# for each host built (linux, windows): simkernel, the programs it runs
# (stripped; not the simulator's own tests), cc/ (what leptos-cc --sim
# compiles Lua C modules with, src/sim/cc), and a fresh root made from the
# drive's items (src/sim/mkroot.sh), its modes listed beside it in
# root.modes (NTFS keeps none, nor does a devkit on a Windows drive).
set -e
umask 022       # the modes do not depend on who builds (Debian's umask is 002)

# Never delete what someone put there: only a devkit made here (it has
# .devkit), or the folder's first README.
check_out() {
    if [ -e "$1" ] && [ ! -f "$1/.devkit" ]; then
        other=$(find "$1" -type f ! -path "$1/README.md")
        if [ -n "$other" ]; then
            echo "mkdevkit: $1 holds files a devkit did not make; move them away first:" >&2
            echo "$other" | head -5 >&2
            exit 1
        fi
    fi
}

if [ "$1" = --sim ]; then
    OUT=$2
    shift 2
    ROOT=$(cd "$(dirname "$0")/.." && pwd)
    rm -rf "$OUT/sim"
    for hd in "$@"; do
        host=${hd%%=*} D=${hd#*=} S=$OUT/sim/${hd%%=*}
        case $host in
            windows) X=.exe STRIP=x86_64-w64-mingw32-strip LINKS=files ;;
            *)       X= STRIP=strip LINKS= ;;
        esac
        mkdir -p "$S/bin"
        $STRIP -o "$S/simkernel$X" "$D/simkernel$X"
        for f in "$D"/bin/*; do
            case ${f##*/} in simfstest|simgfx|simcalc) continue ;; esac
            $STRIP -o "$S/bin/${f##*/}" "$f"
        done
        cp -r "$D/cc" "$S/cc" && rm -f "$S/cc/.stamp"
        MKROOT_LINKS=$LINKS sh "$ROOT/src/sim/mkroot.sh" "$S/root" "$D/root.items" > /dev/null
        cp "$D"/root/bin/* "$S/root/bin/"
        (cd "$S/root" && find . -mindepth 1 ! -type l -printf '%m /%P\n' | sort) > "$S/root.modes"
        cat "$OUT/VERSION" > "$S/VERSION"
        echo "sim $host" >> "$S/VERSION"
        echo "Put the $host simulator in $S/ ($(du -sh "$S" | cut -f1))"
    done
    exit 0
fi

if [ "$1" = --copy ]; then
    check_out "$3"
    mkdir -p "$3"
    { [ ! -f "$3/.devkit" ] || cat "$3/.devkit"; ls -A "$2"; } | sort -u > "$3/.devkit.new"
    while read -r x; do
        case $x in ''|.|..|*/*|.devkit|.devkit.new) ;; *) rm -rf "${3:?}/$x" ;; esac
    done < "$3/.devkit.new"
    for x in $(ls -A "$2"); do
        [ "$x" = .devkit ] || cp -r "$2/$x" "$3/"
    done
    rm -f "$3/.devkit.new"
    ls -A "$2" > "$3/.devkit"           # last: a copy cut short is made again
    echo "Copied the devkit to $3/"
    exit 0
fi

OUT=$1 DEVROOT=$2 DP=$3 MKPACK=$4 PACKKEY=$5 VERSION=$6 LINK_ORDER=$7 LIBS=$8
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SRC=$ROOT/src/devkit

# The documents of docs/ that a developer needs (docs/lua_api.md goes to lua/).
DOCS="manifest.md gfx_api.md mgf.md lept2d.md office.md sheet.md mail.md pim.md printing.md pack_keys.md tinycc.md form_dialog.md file_types.md threads.md virtual-machines.md sdl2.md \
      opengl.md video.md clipboard.md screenshots.md desktop.md gamepads.md porting-games.md games.md daemons.md sound.md shared_libraries.md"

check_out "$OUT"
rm -rf "$OUT"
mkdir -p "$OUT/bin" "$OUT/lib" "$OUT/docs" "$OUT/lua"

# Headers and libraries.
cp -r "$DEVROOT/usr/include" "$OUT/include"
cp "$DEVROOT/usr/lib/crt1.o" "$DEVROOT/usr/lib/crti.o" "$DEVROOT/usr/lib/crtn.o" "$OUT/lib/"
for x in $LIBS; do
    cp "$DP/lib$x.so" "$OUT/lib/lib$x.so"
done
sh "$ROOT/tools/mkpc.sh" "$OUT" > /dev/null         # lib/pkgconfig
cp -r "$SRC/cmake" "$OUT/"                           # the CMake toolchain file

# Tools.
cp "$MKPACK" "$PACKKEY" "$OUT/bin/"
sed -e "s/@VERSION@/$VERSION/" -e "s/@LINK_ORDER@/$LINK_ORDER/" "$SRC/bin/leptos-cc.in" > "$OUT/bin/leptos-cc"
cp "$SRC/bin/lapp-new" "$SRC/bin/leptos-sim" "$OUT/bin/"
sed 's/$/\r/' "$SRC/bin/leptos-sim.cmd" > "$OUT/bin/leptos-sim.cmd"     # cmd reads CRLF
chmod 755 "$OUT"/bin/*

# Documents and templates, and the licences of what is in here.
sh "$ROOT/tools/mklicenses.sh" "$OUT/licenses"
sed "s/@VERSION@/$VERSION/" "$SRC/README.md" > "$OUT/README.md"
cp "$SRC"/docs/*.md "$OUT/docs/"
for d in $DOCS; do
    cp "$ROOT/docs/$d" "$OUT/docs/"
done
cp "$SRC"/lua/*.md "$ROOT/docs/lua_api.md" "$OUT/lua/"
cp -r "$SRC/templates" "$OUT/"
python3 "$ROOT/tools/md2html.py" "$OUT" "$OUT/README.md" "$OUT"/docs/*.md "$OUT"/lua/*.md

{
    echo "LeptOS $VERSION"
    echo "devkit made $(date -u +%Y-%m-%d) from $(git -C "$ROOT" describe --always --dirty 2>/dev/null || echo "an unknown revision")"
} > "$OUT/VERSION"
touch "$OUT/.devkit"
echo "Made the devkit in $OUT/ (LeptOS $VERSION)"
