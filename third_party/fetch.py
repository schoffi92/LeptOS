#!/usr/bin/env python3
"""Get the third-party sources LeptOS is built from.

They are not in this repository. This script downloads the original releases
named in sources.json, takes the files LeptOS uses out of them, applies the
changes in patches/, and compares every file with files.sha256. Nothing is
written that is not exactly what LeptOS was built and tested with.

  python3 third_party/fetch.py              what is missing
  python3 third_party/fetch.py SDL2 curl    only these
  python3 third_party/fetch.py --check      only look: is everything there?
  python3 third_party/fetch.py --force      also replace files that were changed here
  python3 third_party/fetch.py --keep       keep the downloads (third_party/downloads)

It needs Python 3.8 and the patch command (Git for Windows has one, too).
"""
import argparse
import concurrent.futures
import hashlib
import http.client
import io
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.request
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
DOWNLOADS = os.path.join(HERE, "downloads")
STAMP = os.path.join(HERE, ".fetched")          # the Makefile compares it with files.sha256
LIST = os.path.join(HERE, "files.sha256")


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def read(path):
    with open(path, "rb") as f:
        return f.read()


def wanted():
    """{package: {path: sha256}}, from files.sha256 (sha256sum's format)."""
    packages = {}
    with open(LIST, encoding="utf-8") as f:
        for line in f:
            digest, path = line.rstrip("\n").split("  ", 1)
            packages.setdefault(path.split("/")[0], {})[path] = digest
    return packages


def state(files):
    """What is missing, and what is there but different."""
    missing, changed = [], []
    for path, digest in files.items():
        full = os.path.join(HERE, path)
        if not os.path.isfile(full):
            missing.append(path)
        elif sha256(read(full)) != digest:
            changed.append(path)
    return missing, changed


def download(package, number, source):
    """One archive or file: from the first address that gives the right one."""
    kept = os.path.join(DOWNLOADS, "%s-%d-%s" % (package, number, source["urls"][0][0].rsplit("/", 1)[1]))
    good = [digest for _, digest in source["urls"]]
    if os.path.isfile(kept):
        data = read(kept)
        if None in good or sha256(data) in good:
            return data
    errors = []
    for url, digest in source["urls"]:
        for attempt in range(4):
            time.sleep(2 * attempt)
            try:
                request = urllib.request.Request(url, headers={"User-Agent": "fetch.py"})
                with urllib.request.urlopen(request, timeout=60) as answer:
                    data = answer.read()
            except (OSError, ValueError, http.client.HTTPException) as e:   # the last: it broke off
                errors.append("%s: %s" % (url, e))
                continue
            if digest and sha256(data) != digest:
                errors.append("%s: not the expected file (SHA-256 %s)" % (url, sha256(data)))
                break
            with open(kept + ".part", "wb") as f:
                f.write(data)
            os.replace(kept + ".part", kept)
            return data
    raise RuntimeError("\n  ".join(["no address worked:"] + errors))


def deb_data(data):
    """A Debian package is an ar archive; its files are in data.tar.*."""
    at = 8
    while at + 60 <= len(data):
        name, size = data[at:at + 16].decode().strip(), int(data[at + 48:at + 58])
        if name.startswith("data.tar"):
            return data[at + 60:at + 60 + size]
        at += 60 + size + size % 2
    raise RuntimeError("no data.tar in the package")


def members(url, data):
    """{name: (bytes, executable)} of an archive, or of the one file it is."""
    name = url.rsplit("/", 1)[1]
    if name.endswith(".deb"):
        data, name = deb_data(data), "data.tar"
    if name.endswith(".zip"):
        with zipfile.ZipFile(io.BytesIO(data)) as z:
            return {i.filename: (z.read(i), False) for i in z.infolist() if not i.is_dir()}
    if ".tar" in name:
        found = {}
        with tarfile.open(fileobj=io.BytesIO(data)) as t:
            for m in t:
                if m.isfile():
                    path = m.name[2:] if m.name.startswith("./") else m.name
                    found[path] = (t.extractfile(m).read(), bool(m.mode & 0o100))
        return found
    return {name: (data, False)}


def patch(folder, file):
    if not shutil.which("patch"):
        raise RuntimeError("the patch command is missing (apt-get install patch)")
    done = subprocess.run(["patch", "-p1", "--binary", "-s", "--no-backup-if-mismatch", "-i", file],
                          cwd=folder, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if done.returncode:
        raise RuntimeError("%s does not apply:\n%s" % (file, done.stdout.decode(errors="replace")))


def get(package, sources, files, force):
    """All files of one package, checked, then put in place."""
    missing, changed = state(files)
    if not missing and not changed:
        return "there"
    if changed and not force:
        raise RuntimeError("changed here: %s%s\n  --force replaces them" %
                           (", ".join(changed[:5]), ", ..." if len(changed) > 5 else ""))
    left = dict(files)
    with tempfile.TemporaryDirectory(prefix="leptos-" + package.replace("/", "-")) as work:
        runnable = set()
        for number, source in enumerate(sources):
            found = members(source["urls"][0][0], download(package, number, source))
            # Archives made for a branch or commit have a top folder that
            # depends on who made them: "*" stands for it.
            for start, to in source["take"]:
                if start.startswith("*/"):
                    start = next(iter(found)).split("/")[0] + start[1:]
                for path in list(left):
                    member = start + path[len(to):]
                    if path.startswith(to) and member in found:
                        data, x = found[member]
                        full = os.path.join(work, path)
                        os.makedirs(os.path.dirname(full), exist_ok=True)
                        with open(full, "wb") as f:
                            f.write(data)
                        if x:
                            runnable.add(path)
                        del left[path]
        if left:
            raise RuntimeError("not in the downloads: " + ", ".join(list(left)[:5]))
        fix = os.path.join(HERE, "patches", package + ".patch")
        if os.path.isfile(fix):
            patch(os.path.join(work, package), fix)
        for path, digest in files.items():
            if sha256(read(os.path.join(work, path))) != digest:
                raise RuntimeError("not as expected: " + path)
        for path in files:
            to = os.path.join(HERE, path)
            os.makedirs(os.path.dirname(to), exist_ok=True)
            shutil.copyfile(os.path.join(work, path), to + ".part")
            if path in runnable:
                try:
                    os.chmod(to + ".part", 0o755)
                except OSError:
                    pass                # a shared folder, say
            os.replace(to + ".part", to)
    return "%d files" % len(files)


def main():
    options = argparse.ArgumentParser(description="Get the third-party sources LeptOS is built from.")
    options.add_argument("packages", nargs="*", help="only these (the folders' names)")
    options.add_argument("--check", action="store_true", help="only look whether everything is there")
    options.add_argument("--force", action="store_true", help="replace files that were changed here")
    options.add_argument("--keep", action="store_true", help="keep the downloads")
    options = options.parse_args()
    packages = wanted()
    with open(os.path.join(HERE, "sources.json"), encoding="utf-8") as f:
        sources = json.load(f)
    for name in options.packages:
        if name not in packages:
            sys.exit("no such package: %s (there are: %s)" % (name, " ".join(sorted(packages))))
    names = options.packages or sorted(packages)
    bad = 0
    if options.check:
        for name in names:
            missing, changed = state(packages[name])
            if missing or changed:
                bad += 1
                print("%s: %d files missing, %d changed" % (name, len(missing), len(changed)))
    else:
        os.makedirs(DOWNLOADS, exist_ok=True)
        with concurrent.futures.ThreadPoolExecutor(4) as pool:
            jobs = {pool.submit(get, n, sources[n], packages[n], options.force): n for n in names}
            for job in concurrent.futures.as_completed(jobs):
                try:
                    print("%s: %s" % (jobs[job], job.result()), flush=True)
                except Exception as e:  # say which one, and go on with the others
                    bad += 1
                    print("%s: FAILED: %s" % (jobs[job], e), flush=True)
    if bad:
        sys.exit("%d of %d packages are not complete." % (bad, len(names)))
    if not options.packages:
        shutil.copyfile(LIST, STAMP)
        if not options.check and not options.keep:
            shutil.rmtree(DOWNLOADS, ignore_errors=True)
    print("Everything is there." if not options.packages else "Done.")


if __name__ == "__main__":
    main()
