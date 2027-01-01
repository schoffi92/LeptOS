#!/usr/bin/env python3
"""patchcheck.py - the host test of mkpatch.py (make patch-check).

  patchcheck.py <packkey> <patchsign> <work dir>

Makes two small releases that differ in a program, a library link, a
removed file, a boot module and the version, a throwaway patch key, and
the patch between them; then checks its layout, hashes and signature, and
that tampering, another key and the /etc rule are caught.
"""
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
MKPATCH = [sys.executable, os.path.join(HERE, "mkpatch.py")]
fails = 0


def check(cond, what, got=""):
    global fails
    print("patch-check: %s %s%s" % ("PASS" if cond else "FAIL", what, (" (got %s)" % got) if got != "" else ""))
    if not cond:
        fails += 1


def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)


def make_tree(root, version, ls, libver, extra, kernel, etc_extra=None):
    write(root + "/src/ls", ls)
    write(root + "/src/libz", b"libz " + libver.encode())
    write(root + "/src/os-release", ('PRETTY_NAME="LeptOS %s (Test)"\nVERSION_ID="%s"\nID=lept\n'
                                     % (version, version)).encode())
    write(root + "/src/fstab", etc_extra or b"/ ratfs\n")
    write(root + "/src/registry", b"registry " + version.encode())
    write(root + "/src/kernel.elf", kernel)
    write(root + "/src/hello.lua", b"print 'hello'\n")
    items = ["bin/", "bin/ls:0755=%s/src/ls" % root, "lib/libz.so.%s:0755=%s/src/libz" % (libver, root),
             "lib/libz.so.1@libz.so.%s" % libver, "etc/os-release:0644=%s/src/os-release" % root,
             "etc/fstab:0644=%s/src/fstab" % root, "var/lib/pkg/registry:0644=%s/src/registry" % root,
             "home/jack/notes.txt:0644:1000:100=%s/src/hello.lua" % root, root + "/src/hello.lua"]
    if extra:
        write(root + "/src/old", b"an old program")
        items.append("bin/old:0755=%s/src/old" % root)
    with open(root + "/items.txt", "w") as f:
        f.write("\n".join(items) + "\n")
    out = root + "/release"
    subprocess.run(MKPATCH + ["release", out, version, root + "/items.txt", "boot:kernel.elf=%s/src/kernel.elf" % root],
                   check=True, stdout=subprocess.DEVNULL)
    return out


def main():
    packkey, patchsign, work = sys.argv[1:4]
    if os.path.isdir(work):
        shutil.rmtree(work)
    os.makedirs(work)
    key, pub = work + "/test-patch.key", work + "/test-patch.pub"
    other, other_pub = work + "/other.key", work + "/other.pub"
    for k, p in ((key, pub), (other, other_pub)):
        subprocess.run([packkey, k, p, "patch"], check=True, stderr=subprocess.DEVNULL)

    a = make_tree(work + "/a", "2027.1", b"ls one", "1.4.0", True, b"kernel one")
    b = make_tree(work + "/b", "2027.2", b"ls two, longer", "1.4.1", False, b"kernel two")
    lines = open(a + "/files.txt").read()
    check("file\t/bin/ls\t0755\t0\t0\t" + hashlib.sha256(b"ls one").hexdigest() in lines, "release: a file's line")
    check("link\t/lib/libz.so.1\tlibz.so.1.4.0" in lines, "release: a link's line")
    check("file\t/hello.lua\t0644" in lines, "release: a plain item goes to the root")
    check("file\t/home/jack/notes.txt\t0644\t1000\t100" in lines, "release: the owner")
    check(os.path.isfile(a + "/boot/kernel.elf"), "release: the boot module's copy")

    r = subprocess.run(MKPATCH + ["patch", "--from", a, "--to", b, "--key", key, "--sign", patchsign,
                                  "--out", work], capture_output=True, text=True)
    lp = work + "/leptos-2027.1-to-2027.2.lpatch"
    check(r.returncode == 0 and os.path.isfile(lp), "patch: made", r.stderr.strip())
    if not os.path.isfile(lp):
        sys.exit(1)

    with open(lp, "rb") as f:
        head = f.read(30 + 8 + 26)
    sig, ver, flags, method = struct.unpack("<IHHH", head[:10])
    nlen = struct.unpack("<H", head[26:28])[0]
    check(sig == 0x04034b50 and method == 0 and head[30:30 + nlen] == b"mimetype"
          and head[38:38 + 26] == b"application/x-leptos-patch",
          "the first entry is mimetype, stored, its text at offset 38")

    z = zipfile.ZipFile(lp)
    names = z.namelist()
    check(names[:2] == ["mimetype", "manifest.json"] and names[-2:] == ["SHA256SUMS", "SHA256SUMS.minisig"],
          "the entries' order", names)
    check(z.getinfo("files/bin/ls").compress_type == zipfile.ZIP_DEFLATED, "files are deflated")
    m = json.loads(z.read("manifest.json"))
    byp = {e["path"]: e for e in m["files"]}
    check(m["from"] == "2027.1" and m["to"] == "2027.2" and m["id"] == "2027.2", "manifest: the versions")
    ls = byp.get("/bin/ls", {})
    check(ls.get("action") == "replace" and ls.get("old_sha256") == hashlib.sha256(b"ls one").hexdigest()
          and ls.get("sha256") == hashlib.sha256(b"ls two, longer").hexdigest() and ls.get("mode") == "0755",
          "manifest: a changed program, with both hashes", ls)
    check(byp.get("/lib/libz.so.1.4.1", {}).get("action") == "add", "manifest: a new library")
    check(byp.get("/lib/libz.so.1", {}) == {"path": "/lib/libz.so.1", "action": "link", "target": "libz.so.1.4.1"},
          "manifest: a link moved", byp.get("/lib/libz.so.1"))
    check(byp.get("/lib/libz.so.1.4.0", {}).get("action") == "remove" and "old_sha256" in byp["/lib/libz.so.1.4.0"],
          "manifest: an old library removed")
    check(byp.get("/bin/old", {}).get("action") == "remove", "manifest: a program removed")
    check(not any(p.startswith(("/etc/", "/var/", "/home/")) for p in byp), "manifest: no /etc, /var, /home",
          [p for p in byp if p.startswith(("/etc/", "/var/", "/home/"))])
    check(m["os_release"] == {"PRETTY_NAME": "LeptOS 2027.2 (Test)", "VERSION_ID": "2027.2"},
          "manifest: the changed os-release lines", m["os_release"])
    check(m["boot"] == [{"module": "kernel.elf", "action": "replace", "sha256": hashlib.sha256(b"kernel two").hexdigest(),
                         "size": 10, "old_sha256": hashlib.sha256(b"kernel one").hexdigest()}] and m["reboot"],
          "manifest: the new kernel, a restart", m["boot"])
    check(m.get("boot_order") == {"from": ["kernel.elf"], "to": ["kernel.elf"]},
          "manifest: boot_order, both sets in GRUB's order", m.get("boot_order"))
    check("files/hello.lua" not in names and "files/bin/old" not in names, "unchanged and removed files are not carried")

    sums = z.read("SHA256SUMS").decode()
    listed = {}
    for line in sums.splitlines():
        h, n = line.split("  ", 1)
        listed[n] = h
    check(set(listed) == set(names) - {"SHA256SUMS", "SHA256SUMS.minisig"}, "SHA256SUMS lists every other entry")
    check(all(hashlib.sha256(z.read(n)).hexdigest() == h for n, h in listed.items()), "every hash matches")

    write(work + "/v/SHA256SUMS", z.read("SHA256SUMS"))
    write(work + "/v/SHA256SUMS.minisig", z.read("SHA256SUMS.minisig"))
    trusted = "leptos-patch 2027.2 2027.1 2027.2"

    def verify(p, comment=trusted):
        return subprocess.run([patchsign, "-V", p, work + "/v/SHA256SUMS", comment],
                              capture_output=True).returncode == 0
    check(verify(pub), "the signature, by the patch key, with the trusted comment")
    check(not verify(other_pub), "another key is refused")
    check(not verify(pub, "leptos-patch 2027.2 2027.0 2027.2"), "another upgrade path is refused")
    write(work + "/v/SHA256SUMS", z.read("SHA256SUMS").replace(b"files/bin/ls", b"files/bin/sh"))
    check(not verify(pub), "a changed SHA256SUMS is refused")

    # /etc changed: refused, unless allowed.
    c = make_tree(work + "/c", "2027.2", b"ls two, longer", "1.4.1", False, b"kernel two", etc_extra=b"/ ext2\n")
    r = subprocess.run(MKPATCH + ["patch", "--from", a, "--to", c, "--key", key, "--sign", patchsign,
                                  "--out", work + "/c"], capture_output=True, text=True)
    check(r.returncode != 0 and "/etc/fstab" in r.stderr, "a changed /etc file stops the patch", r.stderr.strip()[:60])
    r = subprocess.run(MKPATCH + ["patch", "--from", a, "--to", c, "--key", key, "--sign", patchsign,
                                  "--out", work + "/c", "--allow-etc", "/etc/fstab"], capture_output=True, text=True)
    m = json.loads(zipfile.ZipFile(work + "/c/leptos-2027.1-to-2027.2.lpatch").read("manifest.json")) if r.returncode == 0 else {}
    check(any(e["path"] == "/etc/fstab" for e in m.get("files", [])), "... and is carried with --allow-etc")
    r = subprocess.run(MKPATCH + ["patch", "--from", a, "--to", a, "--key", key, "--sign", patchsign,
                                  "--out", work + "/d"], capture_output=True, text=True)
    check(r.returncode != 0, "a patch from a version to itself is refused")
    r = subprocess.run(MKPATCH + ["patch", "--from", b, "--to", b, "--key", key, "--sign", patchsign,
                                  "--out", work + "/d", "--to-version", "2027.3"], capture_output=True, text=True)
    check(r.returncode != 0 and "nothing changed" in r.stderr, "... and one with nothing changed", r.stderr.strip())
    r = subprocess.run(MKPATCH + ["patch", "--from", a, "--to", b, "--key", key, "--sign", patchsign,
                                  "--out", work + "/e", "--to-version", "2027.5"], capture_output=True, text=True)
    m = json.loads(zipfile.ZipFile(work + "/e/leptos-2027.1-to-2027.5.lpatch").read("manifest.json")) if r.returncode == 0 else {}
    check(m.get("title") == "LeptOS 2027.5 (Test)"
          and m.get("os_release") == {"PRETTY_NAME": "LeptOS 2027.5 (Test)", "VERSION_ID": "2027.5"},
          "--to-version: the title and every os-release line name the new version", str((m.get("title"), m.get("os_release"))))

    # What it is for.
    check(byp and json.loads(z.read("manifest.json")).get("kind") == "other", "kind: other, if not said")
    r = subprocess.run(MKPATCH + ["patch", "--from", a, "--to", b, "--key", key, "--sign", patchsign,
                                  "--out", work + "/f", "--to-version", "2027.1a", "--kind", "security"], capture_output=True, text=True)
    m = json.loads(zipfile.ZipFile(work + "/f/leptos-2027.1-to-2027.1a.lpatch").read("manifest.json")) if r.returncode == 0 else {}
    check(m.get("kind") == "security" and m.get("to") == "2027.1a", "--kind security, to a version with a letter", r.stderr.strip())
    r = subprocess.run(MKPATCH + ["patch", "--from", a, "--to", b, "--key", key, "--sign", patchsign,
                                  "--out", work + "/g", "--kind", "urgent"], capture_output=True, text=True)
    check(r.returncode != 0, "an unknown kind is refused")

    print("patch-check: %s" % ("all passed" if fails == 0 else "%d FAILED" % fails))
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main()
