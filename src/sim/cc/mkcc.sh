#!/bin/sh
# src/sim/cc/mkcc.sh - the folder simcc works in, for one host (mk/sim.mk):
#
#   mkcc.sh <out> <linux|windows> <rename.txt> <exports.txt>
#
# simcc itself; the headers a module sees before the PC's own: the
# simulator's (src/sim/posix/include, and src/sim/posix/win on Windows) and
# Lua's; and the two lists. A header there that includes one of LeptOS's by
# a path in this repository gets its text instead: the folder is copied
# into the devkit.
set -e
OUT=$1 host=$2
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)

rm -rf "$OUT/include"
mkdir -p "$OUT/include"
take() {
    (cd "$1" && find . -name '*.h') | while read -r h; do
        h=${h#./}
        mkdir -p "$OUT/include/$(dirname "$h")"
        awk -v dir="$(dirname "$1/$h")" '
            /^#include "\.\.\// {
                file = $2; gsub(/"/, "", file); file = dir "/" file
                while ((r = (getline line < file)) > 0) print line
                if (r < 0) { print "mkcc: cannot read " file > "/dev/stderr"; exit 1 }
                next
            }
            { print }' "$1/$h" > "$OUT/include/$h"
    done
}
[ "$host" != windows ] || take "$ROOT/src/sim/posix/win"
rm -f "$OUT/include/dlfcn.h"
take "$ROOT/src/sim/posix/include"
for h in lua.h luaconf.h lauxlib.h lualib.h; do
    cp "$ROOT/third_party/lua/$h" "$OUT/include/"
done
cp "$3" "$OUT/rename.txt"
[ "$4" = "$OUT/exports.txt" ] || cp "$4" "$OUT/exports.txt"
cp "$ROOT/src/sim/cc/simcc" "$OUT/simcc"
chmod 755 "$OUT/simcc"
echo "$host" > "$OUT/host"
