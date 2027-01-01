#!/usr/bin/env python3
"""mktestpatches.py - the patches patchtest applies at boot (tests pack).

  mktestpatches.py <patchsign> <patch key> <packkey> <out dir>

Writes in <out dir>:
  from/...           a small system tree at "2027.1": bin/hello, bin/old,
                     lib/libz.so.1.4.0, etc/os-release (patchtest copies it
                     to /tmp and adds the link lib/libz.so.1)
  good.lpatch        2027.1 to 2027.2, signed with the build's patch key
                     (so /etc/patch/keys/build.pub trusts it): bin/hello
                     replaced, bin/new added (setuid), bin/old removed, libz 1.4.1
                     added, its link moved, 1.4.0 removed, os-release lines
  tampered.lpatch    good.lpatch with files/bin/hello changed after signing
  otherkey.lpatch    the same patch signed by a key nobody trusts
  wrongfrom.lpatch   from 2027.0, signed with the build's key
  boot.lpatch        good.lpatch's changes and boot modules: kernel.elf
                     replaced, new.elf added, old.elf removed, hello.elf
                     kept (patchtest's boot partition: a flat one with
                     kernel, hello, old)
  prog.lpatch        2027.1 to 2027.1a: bin/hello alone, no boot module
  later.lpatch       2027.1a to 2027.2, with boot.lpatch's boot modules
patchtest.c knows the contents below; change both together.
"""
import os
import shutil
import subprocess
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
MKPATCH = [sys.executable, os.path.join(HERE, "mkpatch.py")]

OS_RELEASE = ('# /etc/os-release of patchtest\'s tree\nPRETTY_NAME="LeptOS %s (Test)"\nNAME="LeptOS"\n'
              'VERSION_ID="%s"\nID=lept\n')


def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)


def release(work, name, version, files, links, boot=()):
    """files: {path: (bytes, mode)}; links: {path: target}; boot: [(file, bytes)]."""
    src = os.path.join(work, name + "-src")
    items = []
    for path, (data, mode) in files.items():
        write(src + path, data)
        items.append("%s:%04o=%s%s" % (path.lstrip("/"), mode, src, path))
    for path, target in links.items():
        items.append("%s@%s" % (path.lstrip("/"), target))
    with open(os.path.join(work, name + "-items.txt"), "w") as f:
        f.write("\n".join(items) + "\n")
    out = os.path.join(work, name)
    bargs = []
    for mod, data in boot:
        write(src + "/boot/" + mod, data)
        bargs.append("boot:%s=%s/boot/%s" % (mod, src, mod))
    subprocess.run(MKPATCH + ["release", out, version, os.path.join(work, name + "-items.txt")] + bargs,
                   check=True, stdout=subprocess.DEVNULL)
    return out


def patch(frm, to, key, sign, out, extra=()):
    os.makedirs(out, exist_ok=True)
    subprocess.run(MKPATCH + ["patch", "--from", frm, "--to", to, "--key", key, "--sign", sign, "--out", out] + list(extra),
                   check=True, stdout=subprocess.DEVNULL)
    names = [n for n in os.listdir(out) if n.endswith(".lpatch")]
    return os.path.join(out, names[0])


def main():
    sign, key, packkey, out = sys.argv[1:5]
    work = os.path.join(out, "work")
    if os.path.isdir(out):
        shutil.rmtree(out)
    os.makedirs(work)
    a_files = {
        "/bin/hello": (b"hello one\n", 0o755),
        "/bin/old": (b"an old program\n", 0o755),
        "/lib/libz.so.1.4.0": (b"libz 1.4.0\n", 0o755),
        "/etc/os-release": ((OS_RELEASE % ("2027.1", "2027.1")).encode(), 0o644),
    }
    a_links = {"/lib/libz.so.1": "libz.so.1.4.0"}
    b_files = {
        "/bin/hello": (b"hello two\n", 0o755),
        "/bin/new": (b"a new program\n", 0o4755),
        "/lib/libz.so.1.4.1": (b"libz 1.4.1\n", 0o755),
        "/etc/os-release": ((OS_RELEASE % ("2027.2", "2027.2")).encode(), 0o644),
    }
    b_links = {"/lib/libz.so.1": "libz.so.1.4.1"}
    a = release(work, "a", "2027.1", a_files, a_links)
    b = release(work, "b", "2027.2", b_files, b_links)
    z = dict(a_files)
    z["/etc/os-release"] = ((OS_RELEASE % ("2027.0", "2027.0")).encode(), 0o644)
    z0 = release(work, "z", "2027.0", z, a_links)

    for path, (data, _) in a_files.items():
        write(os.path.join(out, "from") + path, data)

    # good.lpatch's description, and in Hungarian (lpatch info --lang hu).
    write(work + "/notes.txt", "Fixes for the test tree.\n".encode())
    write(work + "/notes-hu.txt", "Javítások a teszt fához.\n".encode())
    good = patch(a, b, key, sign, os.path.join(work, "good"),
                 ["--notes", work + "/notes.txt", "--notes-lang", "hu=" + work + "/notes-hu.txt"])
    shutil.copyfile(good, os.path.join(out, "good.lpatch"))
    other_key = os.path.join(work, "other.key")
    subprocess.run([packkey, other_key, os.path.join(work, "other.pub"), "patch"], check=True,
                   stderr=subprocess.DEVNULL)
    shutil.copyfile(patch(a, b, other_key, sign, os.path.join(work, "other")), os.path.join(out, "otherkey.lpatch"))
    shutil.copyfile(patch(z0, b, key, sign, os.path.join(work, "wrong")), os.path.join(out, "wrongfrom.lpatch"))

    a2 = release(work, "a2", "2027.1", a_files, a_links,
                 [("kernel.elf", b"kernel one\n"), ("hello.elf", b"hello mod\n"), ("old.elf", b"old mod\n")])
    b2 = release(work, "b2", "2027.2", b_files, b_links,
                 [("kernel.elf", b"kernel two\n"), ("hello.elf", b"hello mod\n"), ("new.elf", b"new mod\n")])
    shutil.copyfile(patch(a2, b2, key, sign, os.path.join(work, "boot")), os.path.join(out, "boot.lpatch"))

    m_files = dict(a_files)
    m_files["/bin/hello"] = (b"hello 1a\n", 0o755)
    m_files["/etc/os-release"] = ((OS_RELEASE % ("2027.1a", "2027.1a")).encode(), 0o644)
    m2 = release(work, "m2", "2027.1a", m_files, a_links,
                 [("kernel.elf", b"kernel one\n"), ("hello.elf", b"hello mod\n"), ("old.elf", b"old mod\n")])
    shutil.copyfile(patch(a2, m2, key, sign, os.path.join(work, "prog")), os.path.join(out, "prog.lpatch"))
    shutil.copyfile(patch(m2, b2, key, sign, os.path.join(work, "later")), os.path.join(out, "later.lpatch"))

    # Tampered: the same entries, bin/hello's contents changed.
    with zipfile.ZipFile(good) as zin, zipfile.ZipFile(os.path.join(out, "tampered.lpatch"), "w") as zout:
        for info in zin.infolist():
            data = zin.read(info.filename)
            if info.filename == "files/bin/hello":
                data = b"hello evil\n"
            zout.writestr(info, data)
    shutil.rmtree(work)


if __name__ == "__main__":
    main()
