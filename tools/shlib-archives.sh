#!/bin/sh
# tools/shlib-archives.sh OUTDIR "OBJS" "ARCHIVES" "EXTRA" "ALLOWED"
#
# Prepares static libraries to be linked whole (--whole-archive) into a
# shared library (mk/sharedlibs.mk: newlib into libc.so). Copies each of
# ARCHIVES to OUTDIR (same file name) without the members a static link
# would never have taken:
#
#   1. duplicates: a member that defines a global symbol OBJS (the
#      library's own objects) or an earlier archive already defines. A
#      static link takes a member only when something still needs it, so
#      the POSIX layer's own rename() wins over newlib's, and libc.a's
#      frexp over libm.a's copy. Linked whole, the two would clash.
#   2. the unbuildable: a member that needs a symbol nothing provides
#      (not OBJS, the kept members, EXTRA, nor a name in ALLOWED), such as
#      newlib's regex users, or its long double complex functions built on
#      functions it does not have. Dropping one can strand another, so this
#      repeats until nothing changes.
#
# OBJS, ARCHIVES, EXTRA: space-separated files. EXTRA only provides symbols
# (libgcc). ALLOWED: symbol names the program supplies (main). Prints what
# it drops, and why.
set -e
out=$1 objs=$2 archives=$3 extra=$4 allowed=$5
NM=${NM:-nm}
AR=${AR:-ar}

mkdir -p "$out"
work=$out/.work.$$
trap 'rm -rf "$work"' EXIT
mkdir -p "$work"

# The symbols the objects and EXTRA define.
"$NM" -g --defined-only $objs 2>/dev/null | awk 'NF == 3 { print $3 }' | sort -u > "$work/objs"
: > "$work/extra"
[ -z "$extra" ] || "$NM" -g --defined-only $extra 2>/dev/null | awk 'NF == 3 { print $3 }' | sort -u > "$work/extra"
for s in $allowed; do echo "$s"; done >> "$work/extra"
# The linker makes this one itself, for any position-independent code.
echo _GLOBAL_OFFSET_TABLE_ >> "$work/extra"

# Every archive member's global symbols, in link order: "archive member type
# symbol". nm -A prints "path:member.o:address T name" or
# "path:member.o:   U name"; the member is the next-to-last ':' field.
: > "$work/table"
for a in $archives; do
    "$NM" -A -g "$a" 2>/dev/null |
        awk -v a="$(basename "$a")" 'NF == 3 { n = split($1, p, ":"); print a, p[n - 1], $2, $3 }' >> "$work/table"
done

awk -v objs="$work/objs" -v extra="$work/extra" '
    BEGIN {
        while ((getline s < objs) > 0) { inobjs[s] = 1; have[s] = 1 }
        while ((getline s < extra) > 0) have[s] = 1
    }
    {
        k = $1 " " $2
        if (!(k in seen)) { seen[k] = 1; order[++n] = k; arch[k] = $1 }
        if ($3 == "U") need[k] = need[k] " " $4
        else if ($3 != "w" && $3 != "v") def[k] = def[k] " " $4
    }
    END {
        # 1. Duplicates, archive by archive in link order.
        for (i = 1; i <= n; i++) {
            k = order[i]
            m = split(def[k], d, " ")
            for (j = 1; j <= m; j++)
                if ((d[j] in inobjs) || ((d[j] in earlier) && earlier[d[j]] != arch[k])) {
                    drop[k] = "defines " d[j] ", defined elsewhere"; break
                }
            if (!(k in drop)) for (j = 1; j <= m; j++) if (!(d[j] in earlier)) earlier[d[j]] = arch[k]
        }
        # 2. Unmet needs, until nothing changes.
        do {
            changed = 0
            delete prov
            for (s in have) prov[s] = 1
            for (i = 1; i <= n; i++) {
                k = order[i]
                if (k in drop) continue
                m = split(def[k], d, " ")
                for (j = 1; j <= m; j++) prov[d[j]] = 1
            }
            for (i = 1; i <= n; i++) {
                k = order[i]
                if (k in drop) continue
                m = split(need[k], d, " ")
                for (j = 1; j <= m; j++)
                    if (!(d[j] in prov)) { drop[k] = "needs " d[j] ", which nothing provides"; changed = 1; break }
            }
        } while (changed)
        for (i = 1; i <= n; i++) if (order[i] in drop) print order[i], drop[order[i]]
    }' "$work/table" > "$work/drop"

for a in $archives; do
    b=$(basename "$a")
    cp "$a" "$work/$b"
    members=$(awk -v b="$b" '$1 == b { print $2 }' "$work/drop")
    awk -v b="$b" '$1 == b { $1 = ""; sub(/^ /, ""); print "  " b ": dropping " $0 }' "$work/drop"
    [ -z "$members" ] || "$AR" d "$work/$b" $members
    mv "$work/$b" "$out/$b"
done
