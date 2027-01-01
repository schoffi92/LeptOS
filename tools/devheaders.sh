#!/bin/sh
# tools/devheaders.sh - what newlib's copied headers need in the devroot
# (mk/drive.mk), so that C++ programs can use them too.
#
#   devheaders.sh <include folder>
#
# Stops if a header is no longer as expected: a new newlib was taken,
# and this has to be looked at again.
set -e
cd "$1"

change() {      # file, sed script, what has to be in the file afterwards
    sed -i "$2" "$1"
    grep -qF -- "$3" "$1" || { echo "devheaders: $1 is not as expected ($3)" >&2; exit 1; }
}

# newlib's two headers without extern "C": a C++ program would look for
# mangled names. It goes around what follows their last #include.
for h in envlock.h envz.h; do
    grep -q 'extern "C"' $h && continue
    awk '
        { line[NR] = $0; if (/^#include/) last = NR; if (/^#endif/) end = NR }
        END {
            if (!last) exit 1
            if (end < last) end = NR + 1
            for (i = 1; i <= NR; i++) {
                if (i == end) print "#ifdef __cplusplus\n}\n#endif"
                print line[i]
                if (i == last) print "\n#ifdef __cplusplus\nextern \"C\" {\n#endif"
            }
            if (end > NR) print "#ifdef __cplusplus\n}\n#endif"
        }' $h > $h.new || { echo "devheaders: $h is not as expected" >&2; exit 1; }
    mv $h.new $h
done

# _READ_WRITE_RETURN_TYPE is defined only where <unistd.h> was read first.
change ssp/unistd.h 's/__ssp_redirect0(_READ_WRITE_RETURN_TYPE, read,/__ssp_redirect0(ssize_t, read,/' '__ssp_redirect0(ssize_t, read,'
