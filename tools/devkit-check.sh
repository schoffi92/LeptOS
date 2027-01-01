#!/bin/sh
# tools/devkit-check.sh - use the devkit as a developer would (make
# devkit-check, mk/devkit.mk): copy it out of the repository, start a
# project from each template, build it and pack it, and look at the result.
#
#   devkit-check.sh <devkit> <work dir>
#
# Prints PASS/FAIL lines; exits 1 if any failed. The built packs stay in
# <work dir>/projects.
set -u
DEVKIT=$1 WORK=$2
SRC=$(cd "$(dirname "$0")/.." && pwd)/src/devkit/check
fails=0
ok()  { if [ "$1" -eq 0 ]; then echo "PASS $2"; else echo "FAIL $2"; fails=$((fails + 1)); fi; }

rm -rf "$WORK"
mkdir -p "$WORK/projects"
cp -r "$DEVKIT" "$WORK/devkit"
DK=$WORK/devkit
cd "$WORK/projects"

for t in c-console c-libapp c-window c-mgf c-opengl c-game c-daemon c-soundcard lua-app lua-cmodule lua-window lua-mgf lua-terminal lua-game; do
    name=$(echo "$t" | tr -d '-' | cut -c1-10)
    "$DK/bin/lapp-new" "$t" "$name" "Check $t" > /dev/null
    ok $? "lapp-new $t $name"
    grep -q "\"name\": \"$name\"" "$name/manifest.json" && grep -q "Check $t" "$name/manifest.json"
    ok $? "$t: the manifest has the name and title"
    case $t in
        c-*)
            make -s -C "$name" > "$WORK/$name.log" 2>&1
            ok $? "$t: make builds the program"
            readelf -l "$name/$name" 2>/dev/null | grep -q "interpreter: /lib/ld.so"
            ok $? "$t: it starts through /lib/ld.so"
            needed=$(readelf -d "$name/$name" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' | tr '\n' ' ')
            case $t in
                c-console) [ "$needed" = "libc.so.2 " ] ;;
                c-libapp)  [ "$needed" = "libclibapp.so libc.so.2 " ] ;;
                c-window)  [ "$needed" = "libgfx.so.2 libintl.so.1 libc.so.2 " ] ;;
                c-mgf)     [ "$needed" = "libmgf.so.1 libintl.so.1 libc.so.2 " ] ;;
                c-opengl)  [ "$needed" = "libSDL2.so.0 libGL.so.1 libc.so.2 " ] ;;
                c-game)    [ "$needed" = "libSDL2.so.0 libgame.so.1 libc.so.2 " ] ;;
                c-daemon)  [ "$needed" = "libdaemon.so.1 libc.so.2 " ] ;;
                c-soundcard) [ "$needed" = "libsound.so.1 libc.so.2 " ] ;;
            esac
            ok $? "$t: it needs only $needed"
            ;;
    esac
    make -s -C "$name" lapp >> "$WORK/$name.log" 2>&1
    ok $? "$t: make lapp makes $name.lapp"
    unzip -l "$name/$name.lapp" 2>/dev/null | grep -q "SHA256SUMS"
    ok $? "$t: the pack has its SHA256SUMS"
done

# Names that hold the templates' own, or are no C identifier.
"$DK/bin/lapp-new" c-console myapp2 > /dev/null && make -s -C myapp2 lapp > "$WORK/myapp2.log" 2>&1 && [ -f myapp2/myapp2.lapp ]
ok $? "lapp-new: a project called myapp2"
"$DK/bin/lapp-new" c-libapp 2-lib > /dev/null && make -s -C 2-lib all lapp > "$WORK/2-lib.log" 2>&1 && [ -f 2-lib/2-lib.lapp ]
ok $? "lapp-new: a project called 2-lib"

# make devkit over an older one: what someone put beside it stays.
OUT=$WORK/copied
mkdir -p "$OUT" && sh "$(dirname "$SRC")/../../tools/mkdevkit.sh" --copy "$DEVKIT" "$OUT" > /dev/null && \
    mkdir "$OUT/mine" && echo keep > "$OUT/mine/main.c" && echo old > "$OUT/docs/gone.md" && \
    sh "$(dirname "$SRC")/../../tools/mkdevkit.sh" --copy "$DEVKIT" "$OUT" > /dev/null && \
    [ "$(cat "$OUT/mine/main.c")" = keep ] && [ ! -e "$OUT/docs/gone.md" ] && [ -x "$OUT/bin/lapp-new" ]
ok $? "make devkit: a new devkit replaces the old one, a project in it stays"
rm -rf "$OUT" && mkdir "$OUT" && echo mine > "$OUT/notes.txt"
! sh "$(dirname "$SRC")/../../tools/mkdevkit.sh" --copy "$DEVKIT" "$OUT" > /dev/null 2>&1 && [ "$(ls "$OUT")" = notes.txt ]
ok $? "make devkit: a folder no devkit made is left alone"
rm -rf "$OUT"

# lua-cmodule: its C module, made by leptos-cc -shared: a shared object
# that needs only LeptOS's Lua and C library, with luaopen_fast, in the pack.
so=luacmodule/lib/lua/fast.so
readelf -h "$so" 2>/dev/null | grep -q "Type: *DYN"
ok $? "lua-cmodule: leptos-cc -shared makes a shared object"
needed=$(readelf -d "$so" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' | tr '\n' ' ')
case $needed in "liblua.so.5.5 "|"liblua.so.5.5 libc.so.2 ") true ;; *) false ;; esac
ok $? "lua-cmodule: it needs liblua.so.5.5 (and libc.so.2) only (got: $needed)"
readelf --dyn-syms "$so" | grep -q " luaopen_fast$" && ! readelf -d "$so" | grep -q TEXTREL
ok $? "lua-cmodule: it exports luaopen_fast, position-independent"
unzip -l luacmodule/luacmodule.lapp 2>/dev/null | grep -q "lib/lua/fast.so"
ok $? "lua-cmodule: the pack holds lib/lua/fast.so"

# c-libapp: a program and a library of its own pack. leptos-cc names the
# library by its file and gives each a RUNPATH into the pack's lib/;
# a program that uses only LeptOS's libraries gets none.
readelf -d clibapp/libclibapp.so | grep -q "(SONAME).*\[libclibapp.so\]"
ok $? "c-libapp: leptos-cc -shared names the library by its file (soname libclibapp.so)"
readelf -d clibapp/clibapp | grep -q "(RUNPATH).*\[\$ORIGIN/../lib\]"
ok $? "c-libapp: the program's RUNPATH is \$ORIGIN/../lib"
! readelf -d cconsole/cconsole | grep -q "RUNPATH"
ok $? "c-console: no RUNPATH (only LeptOS's libraries)"
unzip -l clibapp/clibapp.lapp 2>/dev/null | grep -q "lib/libclibapp.so"
ok $? "c-libapp: the pack holds lib/libclibapp.so"
# mkpack: a needed library neither in /lib nor in the pack is a warning,
# an error with --strict (the template's Makefile packs with --strict).
( cd clibapp && "$DK/bin/mkpack" /tmp/dkck-nolib.lapp manifest.json bin/clibapp=clibapp ) > "$WORK/nolib.log" 2>&1
grep -q "warning: bin/clibapp needs libclibapp.so" "$WORK/nolib.log"
ok $? "mkpack: a program's library missing from the pack is a warning"
( cd clibapp && "$DK/bin/mkpack" --strict /tmp/dkck-nolib.lapp manifest.json bin/clibapp=clibapp ) > /dev/null 2>&1
[ $? -ne 0 ]
ok $? "mkpack --strict: and an error"
rm -f /tmp/dkck-nolib.lapp

# mkpack's look at a Lua pack's scripts: a syntax error stops it, with the
# file and line; a require it cannot find is a warning (--strict: an error);
# one in a comment is not looked at.
cd "$WORK/projects"
rm -rf luabad && cp -r luaapp luabad && rm -f luabad/luaapp.lapp
printf 'local x = = 1\n' >> luabad/src/tally.lua
make -s -C luabad lapp > "$WORK/luabad.log" 2>&1
[ $? -ne 0 ] && grep -q "src/tally.lua:[0-9]*:" "$WORK/luabad.log" && [ ! -f luabad/luaapp.lapp ]
ok $? "mkpack: a Lua syntax error stops the pack, naming the file and line"
cp luaapp/src/tally.lua luabad/src/tally.lua
printf -- '-- require "incomment"\nlocal maybe = pcall(require, "x")\nlocal nope = require("nothere.sub")\n' >> luabad/main.lua
make -s -C luabad lapp > "$WORK/luabad.log" 2>&1 && grep -q 'warning: main.lua:[0-9]*: require "nothere.sub"' "$WORK/luabad.log" \
    && ! grep -q incomment "$WORK/luabad.log" && [ -f luabad/luaapp.lapp ]
ok $? "mkpack: a require not found is a warning (not one in a comment)"
rm -f luabad/luaapp.lapp
"$DK/bin/mkpack" --strict luabad/luaapp.lapp luabad/manifest.json main.lua=luabad/main.lua \
    src/tally.lua=luabad/src/tally.lua tests/tally_test.lua=luabad/tests/tally_test.lua > "$WORK/luabad.log" 2>&1
[ $? -ne 0 ] && grep -q "error: main.lua" "$WORK/luabad.log"
ok $? "mkpack --strict: a require not found is an error"

# lua-app's tests, run by make test in the Linux simulator (lua --test).
if [ -d "$DK/sim/linux" ]; then
    rm -rf "$WORK/test-state"
    LEPTOS_SIM_HOST=linux LEPTOS_SIM_STATE=$WORK/test-state SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
        timeout 120 make -s -C luaapp test > "$WORK/luaapp-test.log" 2>&1 \
        && grep -q "lua --test: 1 file(s), 3 case(s) passed, 0 failed" "$WORK/luaapp-test.log"
    ok $? "lua-app: make test passes its tests in the simulator"
    printf 'test.case("wrong", function() test.eq(1, 2) end)\n' >> luabad/tests/tally_test.lua
    make -s -C luabad lapp > /dev/null 2>&1
    LEPTOS_SIM_HOST=linux LEPTOS_SIM_STATE=$WORK/test-state SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
        timeout 120 make -s -C luabad test > "$WORK/luabad-test.log" 2>&1
    [ $? -ne 0 ] && grep -q "tally_test: FAIL wrong" "$WORK/luabad-test.log"
    ok $? "lua-app: make test fails when a case fails"
fi

# The simulator: the lua-window project run in it (make run's leptos-sim),
# driven by a script on the PC, on each host the devkit has one for. Its
# disk in a folder of the check's own (Windows: on the PC's drive).
cd "$WORK/projects"
printf 'wait\nshot devkitsim\n' > "$WORK/sim-test.txt"
make -n -C luawindow run 2>/dev/null | grep -q 'bin/leptos-sim  *luawindow.lapp'
ok $? "lua-window: make run runs leptos-sim on the pack"
for host in linux windows; do
    [ -d "$DK/sim/$host" ] || continue
    if [ $host = windows ]; then
        t=$(cmd.exe /c 'echo %TEMP%' 2>/dev/null | tr -d '\r')
        [ -n "$t" ] || { echo "SKIP the Windows simulator: not in WSL"; continue; }
        state=$(wslpath -u "$t")/leptos-devkit-check
    else
        state=$WORK/sim-state
    fi
    for proj in luawindow luamgf luagame; do     # gfx, MGF's widgets, a game (require "game")
        rm -rf "$state" "$WORK/shots"; mkdir -p "$state" "$WORK/shots"
        LEPTOS_SIM_HOST=$host LEPTOS_SIM_STATE=$state SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
            LEPTOS_SIM_SHOTS=$([ $host = windows ] && wslpath -m "$state" || echo "$WORK/shots") \
            timeout 120 "$DK/bin/leptos-sim" --test "$WORK/sim-test.txt" $proj/$proj.lapp \
            > "$WORK/sim-$host-$proj.log" 2>&1
        ok $? "leptos-sim ($host): $proj runs, its window comes up"
        shot=$([ $host = windows ] && echo "$state" || echo "$WORK/shots")/devkitsim.png
        [ -s "$shot" ] && cp "$shot" "$WORK/devkitsim-$host-$proj.png"
        ok $? "leptos-sim ($host): a screenshot of $proj"
    done
    if [ $host = linux ]; then
        rm -rf "$WORK/own" && mkdir -p "$WORK/own/root" && echo mine > "$WORK/own/root/file"
        LEPTOS_SIM_HOST=linux LEPTOS_SIM_STATE=$WORK/own timeout 60 "$DK/bin/leptos-sim" -- true > "$WORK/own.log" 2>&1
        [ $? -ne 0 ] && [ "$(cat "$WORK/own/root/file")" = mine ]
        ok $? "leptos-sim: a folder called root that is not the simulator's is not touched"
        [ "$(stat -c %a "$state/root/tmp")" = 1777 ] && [ "$(stat -c %a "$state/root/bin/sh")" = 755 ]
        ok $? "leptos-sim ($host): the root's modes (/tmp 1777, /bin/sh 755)"
    else
        rm -rf "$state"
    fi
done

# lua-cmodule in the simulator: its module built for the PC (leptos-cc
# --sim), its tests, its window, on each host; and what is refused.
cd "$WORK/projects"
for host in linux windows; do
    [ -d "$DK/sim/$host" ] || continue
    if [ $host = windows ]; then
        command -v x86_64-w64-mingw32-gcc > /dev/null || { echo "SKIP C modules for Windows: no MinGW-w64"; continue; }
        t=$(cmd.exe /c 'echo %TEMP%' 2>/dev/null | tr -d '\r')
        [ -n "$t" ] || { echo "SKIP the Windows simulator: not in WSL"; continue; }
        state=$(wslpath -u "$t")/leptos-devkit-check-cmod
        mkdir -p "$state"
        shots=$(wslpath -m "$state")
    else
        state=$WORK/cmod-state shots=$WORK/cmod-state
    fi
    rm -rf "$state"; mkdir -p "$state"
    export LEPTOS_SIM_HOST=$host LEPTOS_SIM_STATE=$state LEPTOS_SIM_SHOTS=$shots SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
    timeout 120 make -s -C luacmodule test > "$WORK/cmod-$host.log" 2>&1 \
        && grep -q "lua --test: 1 file(s), 3 case(s) passed, 0 failed" "$WORK/cmod-$host.log"
    ok $? "lua-cmodule ($host): make test passes its tests in the simulator"
    timeout 120 make -s -C luacmodule run SIM_FLAGS="--test $WORK/sim-test.txt" > "$WORK/cmod-$host-run.log" 2>&1 \
        && [ -s "$state/devkitsim.png" ]
    ok $? "lua-cmodule ($host): make run brings its window up"
    [ -s "$state/devkitsim.png" ] && cp "$state/devkitsim.png" "$WORK/devkitsim-$host-luacmodule.png"
    timeout 120 "$DK/bin/leptos-sim" --mount luacmodule/luacmodule.lapp -- lua --test /apps/luacmodule \
        > "$WORK/cmod-$host-none.log" 2>&1
    [ $? -ne 0 ] && grep -q "leptos-sim --cmodules" "$WORK/cmod-$host-none.log"
    ok $? "leptos-sim ($host): without --cmodules the message says what to do"
    if [ $host = windows ]; then
        bat=$(wslpath -w "$DK/bin/leptos-sim.cmd")
        ( cd "$state" && mkdir -p "with space" && cp "$WORK/projects/luacmodule/build/sim/windows/fast.so" "with space/" \
            && cp "$WORK/projects/luacmodule/luacmodule.lapp" . \
            && WSLENV="LEPTOS_SIM_STATE/p:SDL_VIDEODRIVER:SDL_AUDIODRIVER" timeout 120 cmd.exe /c "$bat" --cmodules "with space" \
               --mount luacmodule.lapp --as 1000 -- lua --test /apps/luacmodule ) > "$WORK/cmod-cmd.log" 2>&1 < /dev/null \
            && grep -q "3 case(s) passed, 0 failed" "$WORK/cmod-cmd.log"
        ok $? "leptos-sim.cmd: --cmodules with a folder"
    fi
    printf '#include "lua.h"\n#include "gfx.h"\nint luaopen_g(lua_State *L) { return L != 0; }\n' > g.c
    ! "$DK/bin/leptos-cc" --sim -shared -o g.so g.c > g.log 2>&1 && grep -q "not LeptOS's other libraries" g.log
    ok $? "leptos-cc --sim ($host): gfx.h is refused, and why"
    printf '#include "lua.h"\nint deflate(void *, int);\nint luaopen_g(lua_State *L) { return deflate(L, 0); }\n' > g.c
    ! "$DK/bin/leptos-cc" --sim -shared -o g.so g.c > g.log 2>&1 && grep -q "not LeptOS's other libraries" g.log && [ ! -f g.so ]
    ok $? "leptos-cc --sim ($host): a function of zlib's is refused too"
    [ $host = linux ] || rm -rf "$state"
    unset LEPTOS_SIM_HOST LEPTOS_SIM_STATE LEPTOS_SIM_SHOTS SDL_VIDEODRIVER SDL_AUDIODRIVER
done
rm -f g.c g.log

# leptos-cc on its own: several files, -c, a library of one's own.
mkdir -p "$WORK/cc" && cd "$WORK/cc"
printf 'int twice(int x) { return 2 * x; }\n' > twice.c
printf '#include <stdio.h>\nint twice(int);\nint main(void) { printf("%%d\\n", twice(21)); return 0; }\n' > main.c
"$DK/bin/leptos-cc" -c twice.c && [ -f twice.o ]
ok $? "leptos-cc -c makes an object file"
ar rcs libtwice.a twice.o && "$DK/bin/leptos-cc" -o archived main.c libtwice.a
ok $? "a source, then an archive it needs, in that order"
ar rcs libtwice.a twice.o && "$DK/bin/leptos-cc" -o prog main.c -L. -ltwice
ok $? "leptos-cc links with a library of one's own"
"$DK/bin/leptos-cc" -o prog2 main.c twice.c
ok $? "leptos-cc builds from two sources"

# Every header, compiled on its own: what a program may include first.
# Left out, each for its reason:
#   leptos/, machine/, ssp/, sys/_*, sys/custom_file.h, sys/tree.h,
#   sys/utime.h   our POSIX layer and newlib's insides, reached through
#                 the standard headers (which are checked)
#   curl/*        but curl/curl.h, which includes the rest
#   ffitarget.h   ffi.h's (it says so)
#   freetype2/freetype/config/*, ftmac.h, fterrdef.h, leptos_ftmodule.h
#                 FreeType's insides; macOS only; the error list (fterrors.h
#                 includes it); the module list
#   SDL2/SDL_config_{macosx,winrt}.h, SDL_egl.h, SDL_opengles*.h,
#   close_code.h  other systems' and OpenGL ES (LeptOS has OpenGL 1.1);
#                 the end of begin_code.h
#   libavcodec/{d3d11va,dxva2,qsv,vdpau,videotoolbox}.h,
#   libavutil/hwcontext_*.h but hwcontext.h
#                 other systems' video hardware (FFmpeg installs them all)
# Some need another header first, as their own documents say: jpeglib.h
# and jerror.h <stdio.h>; GL/glext.h and SDL_opengl_glext.h <GL/gl.h>;
# FreeType's <ft2build.h> and FT_FREETYPE_H; SDL_test_*.h <SDL.h>. webp/sharpyuv/ is
# included as <sharpyuv/...> with -I include/webp, as libsharpyuv.pc says.
mkdir -p "$WORK/headers" && cd "$DK/include"
hn=0 hf=0
for h in $(find . -name '*.h' | sed 's|^\./||' | sort); do
    case $h in
        leptos/*|machine/*|ssp/*|sys/_*|sys/custom_file.h|sys/tree.h|sys/utime.h) continue ;;
        curl/curl.h) ;;
        curl/*|ffitarget.h) continue ;;
        freetype2/freetype/config/*|*/ftmac.h|*/fterrdef.h|*/leptos_ftmodule.h) continue ;;
        SDL2/SDL_config_macosx.h|SDL2/SDL_config_winrt.h|SDL2/SDL_egl.h|SDL2/SDL_opengles*|SDL2/close_code.h) continue ;;
        libavcodec/d3d11va.h|libavcodec/dxva2.h|libavcodec/qsv.h|libavcodec/vdpau.h|libavcodec/videotoolbox.h) continue ;;
        libavutil/hwcontext.h) ;;
        libavutil/hwcontext_*) continue ;;
    esac
    first= inc=$h x=
    case $h in
        jpeglib.h|jerror.h) first='#include <stdio.h>' ;;
        GL/glext.h|SDL2/SDL_opengl_glext.h) first='#include <GL/gl.h>' ;;
        SDL2/SDL_test_*) first='#include <SDL.h>' ;;
        freetype2/ft2build.h) inc=ft2build.h x=-I$DK/include/freetype2 ;;
        freetype2/*) inc=${h#freetype2/} x=-I$DK/include/freetype2
                     first='#include <ft2build.h>
#include <freetype/freetype.h>' ;;
        webp/sharpyuv/*) inc=${h#webp/} x=-I$DK/include/webp ;;
    esac
    hn=$((hn + 1))
    printf '%s\n#include <%s>\nint dk_header_%d;\n' "$first" "$inc" $hn > "$WORK/headers/h.c"
    if ! "$DK/bin/leptos-cc" $x -Wall -Werror -c "$WORK/headers/h.c" -o "$WORK/headers/h.o" \
            2> "$WORK/headers/err"; then
        hf=$((hf + 1))
        echo "     $h: $(grep -m1 error "$WORK/headers/err")"
    fi
done
[ $hf -eq 0 ]
ok $? "every header compiles on its own ($hn headers, $hf failed)"

# LeptOS's own headers, and newlib's, from C++ (the DevKit repository's
# leptos-c++ uses them so): they compile, and what they declare keeps its C
# name. Only the compiler is needed: there is no libc++ here.
if command -v g++ > /dev/null; then
    cxx() { g++ -std=gnu++17 -m64 -nostdinc -nostdinc++ -D__LeptOS__ -D_Static_assert=static_assert -D_GNU_SOURCE \
        -isystem "$DK/include/leptos" -isystem "$DK/include" -isystem "$(gcc -print-file-name=include)" \
        -isystem "$DK/include/SDL2" -I"$DK/include/freetype2" -I"$DK/include/webp" -fpermissive -w "$@"; }
    hn=0 hf=0
    for h in gfx.h image.h audio.h audiodec.h libintl.h mgf.h lept2d.h textlayout.h pdfout.h doc.h officefile.h \
             sheet.h mail.h pim.h print.h lgame.h ldaemon.h lsound.h envlock.h envz.h $(ls lept/*.h rat/*.h) \
             $(cd leptos && find . -name '*.h' ! -name stdatomic.h | sed 's|^\./||'); do
        hn=$((hn + 1))
        printf '#include <%s>\n' "$h" > "$WORK/headers/h.cpp"
        cxx -fsyntax-only "$WORK/headers/h.cpp" 2> "$WORK/headers/err" && continue
        hf=$((hf + 1))
        echo "     $h: $(grep -m1 error "$WORK/headers/err")"
    done
    ok $([ $hf = 0 ]; echo $?) "LeptOS's headers compile as C++ ($hn headers, $hf failed)"
    # (Lua's and FFmpeg's leave extern "C" to the program.)
    { echo '#include <stdint.h>'; echo 'extern "C" {'; grep -E '^#include <(lua|lauxlib|libav|libsw)' "$SRC/everylib.c"; echo '}'
      echo "#include \"$SRC/everylib.c\""; } > "$WORK/headers/every.cpp"
    cxx -c -o "$WORK/headers/every.o" "$WORK/headers/every.cpp" 2> "$WORK/headers/err"
    ok $? "everylib.c compiles as C++"
    mangled=$(nm -u "$WORK/headers/every.o" 2>/dev/null | grep -c ' _Z')
    [ -f "$WORK/headers/every.o" ] && [ "$mangled" = 0 ]
    ok $? "and every library's functions keep their C names ($mangled do not)"
else
    echo "SKIP the headers from C++: no g++"
fi

# Every library linked: one function of each, from its header.
mkdir -p "$WORK/link" && cd "$WORK/link"
"$DK/bin/leptos-cc" -Wall -Werror -I"$DK/include/freetype2" -I"$DK/include/webp" \
    -o everylib "$SRC/everylib.c" > link.log 2>&1
ok $? "a program with a function from every library links"
nlibs=$(ls "$DK"/lib/lib*.so | wc -l)
nneeded=$(readelf -d everylib 2>/dev/null | grep -c '(NEEDED)')
[ "$nneeded" -eq "$nlibs" ]
ok $? "it needs all $nlibs libraries (it needs $nneeded)"

# pkg-config: each .pc resolves, its library is there, and a program built
# with what it says links.
export PKG_CONFIG_LIBDIR="$DK/lib/pkgconfig" PKG_CONFIG_PATH=
pn=0 pf=0
for pc in "$DK"/lib/pkgconfig/*.pc; do
    name=$(basename "$pc" .pc)
    pn=$((pn + 1))
    libs=$(pkg-config --libs "$name" 2>/dev/null) || { pf=$((pf + 1)); echo "     $name: does not resolve"; continue; }
    for l in $libs; do
        case $l in -l*) [ -f "$DK/lib/lib${l#-l}.so" ] || { pf=$((pf + 1)); echo "     $name: no lib${l#-l}.so"; } ;; esac
    done
done
[ $pf -eq 0 ]
ok $? "pkg-config: all $pn .pc files resolve to the devkit's libraries"
pkg-config --modversion zlib libpng sdl2 > /dev/null 2>&1
ok $? "pkg-config: versions (zlib $(pkg-config --modversion zlib), sdl2 $(pkg-config --modversion sdl2))"
cat > pc.c <<'EOF2'
#include <ft2build.h>
#include FT_FREETYPE_H
#include <curl/curl.h>
#include <libavformat/avformat.h>
int main(void) { FT_Library f; return FT_Init_FreeType(&f) + (curl_easy_init() == 0) + (int)avformat_version(); }
EOF2
"$DK/bin/leptos-cc" $(pkg-config --cflags freetype2 libcurl libavformat) -o pc pc.c \
    $(pkg-config --libs freetype2 libcurl libavformat) > pc.log 2>&1 \
    && readelf -d pc | grep -q 'libfreetype' && readelf -d pc | grep -q 'libavformat'
ok $? "a program built with pkg-config's flags (freetype2, libcurl, libavformat)"
unset PKG_CONFIG_LIBDIR PKG_CONFIG_PATH

# CMake, with the toolchain file (if this machine has cmake).
if command -v cmake > /dev/null; then
    rm -rf "$WORK/cmake" && mkdir -p "$WORK/cmake" && cp "$SRC/CMakeLists.txt" "$SRC/cmakecheck.c" "$WORK/cmake/"
    cd "$WORK/cmake"
    { cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE="$DK/cmake/leptos.cmake" && cmake --build build; } > cmake.log 2>&1
    ok $? "cmake builds a project with the toolchain file and pkg-config (cmake.log)"
    readelf -l build/cmakecheck 2>/dev/null | grep -q "interpreter: /lib/ld.so" \
        && readelf -d build/cmakecheck | grep -q libfreetype && readelf -d build/cmakecheck | grep -q libSDL2
    ok $? "cmake: the program starts through /lib/ld.so and needs FreeType and SDL 2"
else
    echo "SKIP cmake: not on this machine"
fi

echo "devkit-check: $([ $fails -eq 0 ] && echo "all passed" || echo "$fails failed")"
[ $fails -eq 0 ]
