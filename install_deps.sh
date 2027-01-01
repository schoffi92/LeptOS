#!/bin/sh
#
# install_deps.sh - install everything the build needs, on Debian, Ubuntu
# and other systems with apt (from Windows: install_deps.bat runs this).
#
#   ./install_deps.sh           install what is missing, then check
#   ./install_deps.sh --check   only check, change nothing
#
# Packages that are there already are left as they are, not upgraded.
# A new tool in the build: add its package below and a check at the end.

set -e

# To build: make, make iso, make disk, make patch, make devkit.
# gawk: Debian's own awk is mawk, which the build is not tried with. libpng
# and zlib are for NetSurf's own build tools. zic, for the time zones, comes
# with libc-bin, always installed.
PACKAGES="build-essential nasm perl python3 gawk gperf bison gettext git unzip
          pkg-config cmake libpng-dev zlib1g-dev
          grub-common grub-pc-bin grub-efi-amd64-bin mtools xorriso"
# The simulator for Linux and for Windows: make sim, make sim SIM_HOST=windows.
PACKAGES="$PACKAGES libsdl2-dev gcc-mingw-w64-x86-64"
# The en_US.UTF-8 locale (made below) for make intl-check.
PACKAGES="$PACKAGES locales"
# To run it: make run, make run-efi.
PACKAGES="$PACKAGES qemu-system-x86 ovmf"
# Made by hand, seldom: the video test clips (tools/make-media.sh) and the
# Retro icons (tools/retroicons).
PACKAGES="$PACKAGES ffmpeg python3-pil"

# Are the tools and files there? Prints each missing one.
check() {
    missing=0
    for tool in make gcc ld ar objcopy strip readelf nasm perl python3 gawk gperf \
                bison msgfmt msgmerge xgettext zic git unzip pkg-config cmake \
                grub-mkrescue grub-mkimage xorriso mformat \
                sdl2-config x86_64-w64-mingw32-gcc qemu-system-x86_64 ffmpeg; do
        # zic is in /usr/sbin, which is not in every user's PATH.
        PATH="$PATH:/usr/sbin:/sbin" command -v "$tool" > /dev/null 2>&1 ||
            { echo "  missing: $tool"; missing=$((missing + 1)); }
    done
    for file in /usr/lib/grub/i386-pc/boot.img /usr/lib/grub/x86_64-efi \
                /usr/share/ovmf/OVMF.fd /usr/include/png.h /usr/include/zlib.h; do
        [ -e "$file" ] || { echo "  missing: $file"; missing=$((missing + 1)); }
    done
    locale -a 2> /dev/null | grep -qi '^en_US\.utf-\?8$' ||
        { echo "  missing: the en_US.UTF-8 locale"; missing=$((missing + 1)); }
    python3 -c 'import PIL' 2> /dev/null ||
        { echo "  missing: Python's PIL"; missing=$((missing + 1)); }
    if [ $missing -gt 0 ]; then
        echo "$missing missing."
        return 1
    fi
    echo "Everything the build needs is installed."
}

case "${1:-}" in
    "") ;;
    --check) check; exit ;;
    *) echo "usage: $0 [--check]" >&2; exit 2 ;;
esac

if ! command -v apt-get > /dev/null 2>&1; then
    echo "ERROR: this script installs with apt (Debian, Ubuntu), which is not here." >&2
    echo "Install these with your system's own package manager:" >&2
    check >&2 || true
    exit 1
fi

need=""
for package in $PACKAGES; do
    [ "$(dpkg-query -W -f '${db:Status-Status}' "$package" 2> /dev/null)" = installed ] ||
        need="$need $package"
done

SUDO=""
if [ "$(id -u)" != 0 ]; then SUDO=sudo; fi
if [ -n "$need" ]; then
    echo "Installing:$need"
    $SUDO apt-get update
    # $need unquoted: one word per package.
    $SUDO env DEBIAN_FRONTEND=noninteractive apt-get install -y $need
fi
locale -a | grep -qi '^en_US\.utf-\?8$' || $SUDO localedef -i en_US -f UTF-8 en_US.UTF-8
check
