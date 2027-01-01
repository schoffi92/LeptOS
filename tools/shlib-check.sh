#!/bin/sh
# tools/shlib-check.sh LIB.so "ALLOWED" [NEEDED.so...] - fail if the shared
# library LIB.so needs a symbol that neither the libraries it is linked
# against (NEEDED) nor the program (the names in ALLOWED, e.g. main)
# provide. ld -shared accepts undefined symbols, so without this the
# mistake would only show when a program is linked (or, worse, when ld.so
# loads it). Weak references may stay undefined: they are 0 when absent.
set -e
lib=$1 allowed=$2
shift 2
NM=${NM:-nm}

have=$(mktemp)
trap 'rm -f "$have"' EXIT
{
    for s in $allowed; do echo "$s"; done
    [ $# -eq 0 ] || "$NM" -D --defined-only "$@" | awk 'NF == 3 { print $3 }'
} | sort -u > "$have"

missing=$("$NM" -D --undefined-only "$lib" |
          awk -v have="$have" 'BEGIN { while ((getline s < have) > 0) ok[s] = 1 }
                               $1 == "U" && !($2 in ok) { print $2 }')
if [ -n "$missing" ]; then
    echo "$lib: needs symbols nothing provides:" >&2
    printf '  %s\n' $missing >&2
    exit 1
fi
