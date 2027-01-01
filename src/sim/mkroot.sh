#!/bin/sh
# mkroot.sh <root> <items file>: the simulator's file system, a folder on
# the PC that simfs serves as LeptOS's "/".
#
# The items are the drive's (mk/drive.mk), one per line, as mkratfs takes
# them:
#   dir/:mode[:uid:gid]          a directory
#   path:mode[:uid:gid]=file     a file, copied from `file`
#   file                         a file at the top, under its own name
#   path@target                  a symbolic link
# Owners are not kept (simfs gives everything under /home/<user> to that
# user, the rest to root), and programs are left out: LeptOS programs do
# not run on the PC (the simulator's own are in its bin/).
#
# Files are copied over what is there; nothing else is removed, so what a
# simulated user saved in the root stays from one build to the next.
#
# MKROOT_LINKS=files (the Windows build): a symbolic link is written as
# simfs keeps one on NTFS (src/sim/fs/simfs_win32.h), a file holding
# "!<leptos-symlink>" and the target.
set -e
root=$1
items=$2
mkdir -p "$root"

while IFS= read -r item; do
    [ -n "$item" ] || continue
    case $item in
    *=*)
        dest=${item%%=*}
        src=${item#*=}
        path=${dest%%:*}
        mode=$(printf '%s' "$dest" | cut -s -d: -f2)
        ;;
    *@*)
        path=${item%%@*}
        target=${item#*@}
        mkdir -p "$root/$(dirname "$path")"
        if [ "${MKROOT_LINKS:-}" = files ]; then
            rm -f "$root/$path"
            printf '!<leptos-symlink>\n%s' "$target" > "$root/$path"
        else
            ln -sfn "$target" "$root/$path"
        fi
        continue
        ;;
    */:*|*/)
        path=${item%%:*}
        mode=$(printf '%s' "$item" | cut -s -d: -f2)
        mkdir -p "$root/$path"
        chmod "${mode:-0755}" "$root/$path"
        continue
        ;;
    *)
        src=$item
        path=$(basename "$item")
        mode=0644
        ;;
    esac
    # A LeptOS program (ELF) would not run here.
    if [ "$(head -c 4 "$src" | od -An -c | tr -d ' ')" = '177ELF' ]; then
        continue
    fi
    mkdir -p "$root/$(dirname "$path")"
    rm -f "$root/$path"
    cp "$src" "$root/$path"
    chmod "${mode:-0644}" "$root/$path"
done < "$items"

# Served by simfs too: as LeptOS's devfs and procfs (empty here), and the
# folders the simulator mounts packs and programs on.
for d in dev proc apps bin; do
    mkdir -p "$root/$d"
    chmod 0755 "$root/$d"
done
