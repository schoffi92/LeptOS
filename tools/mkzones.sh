#!/bin/sh
# tools/mkzones.sh - LeptOS's time zone table from IANA's tzdata.
#
#   tools/mkzones.sh <tzdata folder> > src/drive/usr/share/zoneinfo/zones.txt
#
# <tzdata folder> is tzdata-<version>.tar.gz unpacked
# (https://data.iana.org/time-zones/). Run by hand when a new tzdata comes
# out (a few times a year), and commit zones.txt: the build only copies it.
#
# LeptOS's C library (newlib) knows a zone only as a POSIX TZ rule: the
# offset and, if the zone has summer time, when it starts and ends
# ("CET-1CEST,M3.5.0,M10.5.0/3"). Every compiled tzdata file ends with that
# rule for the zone's current times (RFC 8536, the TZif footer), so this
# compiles the data with the host's zic and takes the last line of each
# zone's file. Past changes of a zone's rules are not kept: dates long ago
# may show with today's offset.
#
# The zones: every one in zone1970.tab and zone.tab (one per country at
# least, so a Dutch user finds Amsterdam), plus UTC.
set -e
SRC=$1
[ -f "$SRC/zone1970.tab" ] || { echo "usage: mkzones.sh <tzdata folder>" >&2; exit 2; }
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
(cd "$SRC" && zic -d "$OUT" africa antarctica asia australasia europe northamerica \
     southamerica etcetera backward) 2> "$OUT.err" || { cat "$OUT.err" >&2; rm -f "$OUT.err"; exit 1; }
rm -f "$OUT.err"

echo "# /usr/share/zoneinfo/zones.txt - the time zones LeptOS knows, made by"
echo "# tools/mkzones.sh from IANA's tzdata $(cat "$SRC/version"). One a line: the zone's name"
echo "# and its POSIX TZ rule (what the C library takes in TZ). /etc/timezone"
echo "# names one (the timezone command, Settings > Date and Time)."
{
    echo UTC
    for tab in zone1970.tab zone.tab; do
        grep -v '^#' "$SRC/$tab" | cut -f3
    done
} | sort -u | while read -r zone; do
    f=$OUT/$zone
    [ -f "$f" ] || { echo "mkzones: no compiled file for $zone" >&2; exit 1; }
    rule=$(tail -n 1 "$f")
    [ -n "$rule" ] || { echo "mkzones: $zone has no TZ rule (an old zic?)" >&2; exit 1; }
    printf '%s %s\n' "$zone" "$rule"
done
