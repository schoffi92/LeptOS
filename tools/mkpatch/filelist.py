#!/usr/bin/env python3
"""filelist.py - the list of the system's files a drive carries.

  filelist.py <items-file> <version> <out>

<items-file> holds the drive's mkratfs items, one per line, as mk/drive.mk
gives them. <out> becomes /usr/share/system/files.txt: a line for every
file (path, mode, owner, SHA-256, size), link and folder. The System
Patcher (sysupgrade, docs/upgrading.md) compares an installed system with
its own list and the new one's. /etc/shadow is left out: its salts change
with every build."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mkpatch import parse_item, sha256_file  # noqa: E402

items, version, out = sys.argv[1:4]
entries = {}
with open(items) as f:
    for item in (line.strip() for line in f):
        if not item:
            continue
        e = parse_item(item)
        if e:
            entries[e[1]] = e
        else:                                   # path/:mode:uid:gid
            p = (item.split(":") + ["", "", ""])[:4]
            path = "/" + p[0].strip("/")
            entries[path] = ("dir", path, int(p[1] or "755", 8), int(p[2] or 0), int(p[3] or 0))
entries.pop("/etc/shadow", None)
lines = ["# The files of LeptOS %s (tools/mkpatch/filelist.py)" % version, "version\t%s" % version]
for path in sorted(entries):
    e = entries[path]
    if e[0] == "file":
        lines.append("file\t%s\t%04o\t%d\t%d\t%s\t%d"
                     % (path, e[2], e[3], e[4], sha256_file(e[5]), os.path.getsize(e[5])))
    elif e[0] == "link":
        lines.append("link\t%s\t%s" % (path, e[2]))
    else:
        lines.append("dir\t%s\t%04o\t%d\t%d" % (path, e[2], e[3], e[4]))
with open(out + ".new", "w", newline="\n") as f:
    f.write("\n".join(lines) + "\n")
os.replace(out + ".new", out)
