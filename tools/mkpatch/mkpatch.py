#!/usr/bin/env python3
"""mkpatch.py - LeptOS releases and system patches, on the build machine.

  mkpatch.py release <dir> <version> <items-file> [--boot-items <file>]
                     [boot:<name>=<file> ...]
      A snapshot of a build in <dir> (replaced if there): files.txt, the
      list of every file, link and boot module with its mode, owner and
      SHA-256, and a copy of each under files/ and boot/. <items-file>
      holds the drive's mkratfs items, one per line, as mk/drive.mk gives
      them (make release writes it). The boot modules: boot:<name>=<file>,
      and the lines of --boot-items, mkbootdisk's "boot/<module>=<file>"
      (named by their file, kernel.elf, ahcid.elf; disk images and packs
      are left out: the drive's files and pkg cover them).

  mkpatch.py patch --from <release> --to <release> --key <secret key>
                   --sign <patchsign> --out <dir>
                   [--to-version V] [--notes file] [--notes-lang ll=file ...]
                   [--allow-etc /etc/x ...]
      The .lpatch that takes a system from one release to the other:
      <out>/leptos-<from>-to-<to>.lpatch, signed. Prints its name.

docs/patching.md is the format. What a patch never carries:
  /home, /tmp, /trash      the users' files
  /etc                     configuration: a changed file stops the patch,
                           unless --allow-etc names it; /etc/os-release is
                           not carried, its changed lines go in the
                           manifest (os_release) and lpatch writes them;
                           /etc/shadow is skipped (salted anew each build)
  /var                     state: a change is reported and left out
"""
import argparse
import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import zipfile

MIMETYPE = b"application/x-leptos-patch"
FIXED_TIME = (1980, 1, 1, 0, 0, 0)          # reproducible zips


def die(msg):
    sys.stderr.write("mkpatch: %s\n" % msg)
    sys.exit(1)


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


# ---- release ---------------------------------------------------------------

def parse_item(item):
    """One mkratfs item -> ("file", path, mode, uid, gid, src) or
    ("link", path, target) or None (a directory)."""
    if "=" in item:
        dest, src = item.split("=", 1)
        parts = dest.split(":")
        path = parts[0]
        mode = int(parts[1], 8) if len(parts) > 1 and parts[1] else 0o644
        uid = int(parts[2]) if len(parts) > 2 else 0
        gid = int(parts[3]) if len(parts) > 3 else 0
        return ("file", "/" + path.strip("/"), mode, uid, gid, src)
    if "@" in item:
        path, target = item.split("@", 1)
        return ("link", "/" + path.strip("/"), target)
    if item.split(":")[0].endswith("/"):
        return None
    return ("file", "/" + os.path.basename(item), 0o644, 0, 0, item)


def cmd_release(args):
    out, version, items_file, boot = args.dir, args.version, args.items, list(args.boot)
    if args.boot_items:
        with open(args.boot_items) as f:
            for line in f:
                line = line.strip()
                if "=" not in line:
                    continue
                src = line.split("=", 1)[1]
                if src.endswith(".img") or "/packs/" in src:
                    continue
                boot.append("boot:%s=%s" % (os.path.basename(src), src))
    with open(items_file) as f:
        items = [line.strip() for line in f if line.strip()]
    entries = {}
    for it in items:
        e = parse_item(it)
        if e:
            entries[e[1]] = e                 # a later item wins, as in mkratfs
    if os.path.isdir(out):
        shutil.rmtree(out)
    os.makedirs(out)
    lines = ["# LeptOS release %s: files.txt, made by make release (tools/mkpatch/mkpatch.py)" % version,
             "version\t%s" % version]
    for path in sorted(entries):
        e = entries[path]
        if e[0] == "link":
            lines.append("link\t%s\t%s" % (path, e[2]))
            continue
        _, _, mode, uid, gid, src = e
        if not os.path.isfile(src):
            die("not a file: %s (for %s)" % (src, path))
        dst = os.path.join(out, "files", path.lstrip("/"))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copyfile(src, dst)
        lines.append("file\t%s\t%04o\t%d\t%d\t%s\t%d" % (path, mode, uid, gid, sha256_file(dst), os.path.getsize(dst)))
    for b in boot:
        if not b.startswith("boot:") or "=" not in b:
            die("a boot module is boot:<name>=<file>: %s" % b)
        name, src = b[5:].split("=", 1)
        dst = os.path.join(out, "boot", name)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copyfile(src, dst)
        lines.append("boot\t%s\t%s\t%d" % (name, sha256_file(dst), os.path.getsize(dst)))
    with open(os.path.join(out, "files.txt"), "w") as f:
        f.write("\n".join(lines) + "\n")
    nfiles = sum(1 for e in entries.values() if e[0] == "file")
    print("mkpatch: release %s in %s: %d files, %d links, %d boot modules"
          % (version, out, nfiles, len(entries) - nfiles, len(boot)))


# ---- patch -----------------------------------------------------------------

def read_release(d):
    files, boot, version = {}, {}, None
    try:
        f = open(os.path.join(d, "files.txt"))
    except OSError:
        die("no release in %s (make release makes one)" % d)
    with f:
        for line in f:
            line = line.rstrip("\n")
            if not line or line.startswith("#"):
                continue
            p = line.split("\t")
            if p[0] == "version":
                version = p[1]
            elif p[0] == "file":
                files[p[1]] = {"kind": "file", "mode": p[2], "uid": int(p[3]), "gid": int(p[4]),
                               "sha256": p[5], "size": int(p[6])}
            elif p[0] == "link":
                files[p[1]] = {"kind": "link", "target": p[2]}
            elif p[0] == "boot":
                boot[p[1]] = {"sha256": p[2], "size": int(p[3])}
    if not version:
        die("%s/files.txt names no version" % d)
    return version, files, boot


def os_release(d):
    kv = {}
    try:
        with open(os.path.join(d, "files", "etc", "os-release")) as f:
            for line in f:
                if "=" in line and not line.startswith("#"):
                    k, v = line.rstrip("\n").split("=", 1)
                    kv[k] = v.strip('"')
    except OSError:
        pass
    return kv


def zinfo(name, compress):
    zi = zipfile.ZipInfo(name, FIXED_TIME)
    zi.compress_type = zipfile.ZIP_DEFLATED if compress else zipfile.ZIP_STORED
    zi.external_attr = 0o644 << 16
    return zi


def cmd_patch(args):
    fv, ffiles, fboot = read_release(args.src)
    tv, tfiles, tboot = read_release(args.dst)
    if args.to_version:
        tv = args.to_version
    if fv == tv:
        die("both releases are %s: a patch goes from one version to another (--to-version)" % fv)
    allow = set(args.allow_etc or [])

    files, problems, notes = [], [], []
    for path in sorted(set(ffiles) | set(tfiles)):
        old, new = ffiles.get(path), tfiles.get(path)
        if old == new:
            continue
        top = path.split("/")[1]
        if top in ("home", "tmp", "trash") or path in ("/etc/shadow", "/etc/os-release"):
            continue
        if top == "etc" and path not in allow:
            problems.append(path)
            continue
        if top == "var":
            notes.append(path)
            continue
        if new is None:
            e = {"path": path, "action": "remove"}
            if old["kind"] == "file":
                e["old_sha256"] = old["sha256"]
        elif new["kind"] == "link":
            e = {"path": path, "action": "link", "target": new["target"]}
            if old and old["kind"] == "file":
                e["old_sha256"] = old["sha256"]
        else:
            e = {"path": path, "action": "replace" if old else "add", "mode": new["mode"],
                 "uid": new["uid"], "gid": new["gid"], "sha256": new["sha256"], "size": new["size"]}
            if old and old["kind"] == "file":
                e["old_sha256"] = old["sha256"]
        files.append(e)
    if problems:
        die("configuration in /etc changed (a patch never carries it; --allow-etc to carry one):\n  "
            + "\n  ".join(problems))
    for p in notes:
        sys.stderr.write("mkpatch: left out (state, not system): %s\n" % p)

    boot = []
    for name in sorted(set(fboot) | set(tboot)):
        old, new = fboot.get(name), tboot.get(name)
        if old == new:
            continue
        if new is None:
            boot.append({"module": name, "action": "remove"})
        else:
            e = {"module": name, "action": "replace" if old else "add", "sha256": new["sha256"], "size": new["size"]}
            if old:
                e["old_sha256"] = old["sha256"]
            boot.append(e)

    fo, to = os_release(args.src), os_release(args.dst)
    if args.to_version:
        # The build still says its own version: put the new one in every
        # line that names it (PRETTY_NAME, VERSION), not only VERSION_ID.
        built = to.get("VERSION_ID", "")
        for k in list(to):
            if built and built in to[k]:
                to[k] = to[k].replace(built, tv)
        to["VERSION_ID"] = tv
    osr = {k: v for k, v in to.items() if fo.get(k) != v}
    if not files and not boot:
        die("nothing changed between %s and %s" % (fv, tv))

    manifest = {
        "format": 1,
        "id": tv,
        "from": fv,
        "to": tv,
        "title": to.get("PRETTY_NAME", "LeptOS %s" % tv),
        "description": open(args.notes).read().strip() if args.notes else "",
        "kind": args.kind,
        "reboot": bool(boot) or any(e["path"].startswith(("/sbin/", "/lib/", "/kernel/")) for e in files),
        "os_release": osr,
        "files": files,
        "boot": boot,
    }
    if args.notes_lang:
        # The description in other languages: the update window shows the
        # user's (lpatch info --lang).
        ds = {}
        for nl in args.notes_lang:
            if "=" not in nl:
                die("--notes-lang is <ll>=<file>: %s" % nl)
            ll, fn = nl.split("=", 1)
            ds[ll] = open(fn, encoding="utf-8").read().strip()
        manifest["descriptions"] = ds
    if boot:
        # The whole sets, in GRUB's order: lpatch makes /boot/<to> from
        # /boot/<from> and the modules in the patch.
        manifest["boot_order"] = {"from": list(fboot), "to": list(tboot)}
    mtext = (json.dumps(manifest, indent=2, ensure_ascii=False) + "\n").encode("utf-8")

    # The entries, in order: mimetype first and stored, as in EPUB.
    entries = [("mimetype", MIMETYPE, False), ("manifest.json", mtext, True)]
    for e in files:
        if e["action"] in ("add", "replace"):
            with open(os.path.join(args.dst, "files", e["path"].lstrip("/")), "rb") as f:
                entries.append(("files" + e["path"], f.read(), True))
    for e in boot:
        if e["action"] != "remove":
            with open(os.path.join(args.dst, "boot", e["module"]), "rb") as f:
                entries.append(("boot/" + e["module"], f.read(), True))
    sums = "".join("%s  %s\n" % (hashlib.sha256(data).hexdigest(), name) for name, data, _ in entries)

    os.makedirs(args.out, exist_ok=True)
    out = os.path.join(args.out, "leptos-%s-to-%s.lpatch" % (fv, tv))
    sums_path = out + ".SHA256SUMS"
    with open(sums_path, "w") as f:
        f.write(sums)
    trusted = "leptos-patch %s %s %s" % (tv, fv, tv)
    r = subprocess.run([args.sign, args.key, sums_path, trusted])
    if r.returncode != 0:
        die("signing failed")
    with open(sums_path + ".minisig", "rb") as f:
        sig = f.read()
    os.remove(sums_path)
    os.remove(sums_path + ".minisig")
    entries += [("SHA256SUMS", sums.encode(), False), ("SHA256SUMS.minisig", sig, False)]
    with zipfile.ZipFile(out + ".new", "w") as z:
        for name, data, compress in entries:
            z.writestr(zinfo(name, compress), data)
    os.replace(out + ".new", out)
    print("mkpatch: %s: %d files, %d boot modules, %d bytes%s"
          % (out, len(files), len(boot), os.path.getsize(out), ", restart needed" if manifest["reboot"] else ""))


def main():
    ap = argparse.ArgumentParser(prog="mkpatch.py")
    sub = ap.add_subparsers(dest="cmd")
    r = sub.add_parser("release")
    r.add_argument("dir")
    r.add_argument("version")
    r.add_argument("items")
    r.add_argument("boot", nargs="*")
    r.add_argument("--boot-items")
    p = sub.add_parser("patch")
    p.add_argument("--from", dest="src", required=True)
    p.add_argument("--to", dest="dst", required=True)
    p.add_argument("--key", required=True)
    p.add_argument("--sign", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--to-version")
    p.add_argument("--kind", choices=("security", "fix", "other"), default="other")
    p.add_argument("--notes")
    p.add_argument("--notes-lang", action="append", default=[])
    p.add_argument("--allow-etc", action="append")
    a = ap.parse_args()
    if a.cmd == "release":
        cmd_release(a)
    elif a.cmd == "patch":
        cmd_patch(a)
    else:
        ap.print_help()
        sys.exit(2)


if __name__ == "__main__":
    main()
