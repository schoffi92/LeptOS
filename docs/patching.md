# System patches

(To upgrade an installed system from a newer version's disc, see
[upgrading.md](upgrading.md).)

A system patch takes an installed LeptOS from one release to the next
(2027.1 to 2027.2): its programs, shared libraries, kernel and boot
modules. It is one signed file, a `.lpatch`. Only root applies one, and
only one signed by a key the system trusts for patches.

Status: the format, the patch key, making patches on the build machine
(P1), applying them with `lpatch` (P2), finishing an interrupted patch
at boot and undoing one (P3), and new kernels and boot modules through
GRUB (P4), the System Update window (P5), and a full round in a VM
through the window (P6) are done.

Apps are not patched: a new version of a pack (`.lapp`) is installed with
`pkg install`, as before (`docs/manifest.md`).

## The .lpatch file

A zip. The entries, in this order:

| Entry | What |
|---|---|
| `mimetype` | first, stored (not compressed): `application/x-leptos-patch`. Its text starts at byte 38 of the file, so the type can be told without reading the zip (as EPUB does) |
| `manifest.json` | what the patch does: below |
| `files/<path>` | the new contents of a file of the system, by its path from the root: `files/bin/ls` is `/bin/ls`. Deflated |
| `boot/<module>` | a new kernel or boot module, by its file name on the boot partition: `boot/kernel.elf`, `boot/ahcid.elf`. Deflated |
| `SHA256SUMS` | `<sha256>  <entry>` for every entry above, as `sha256sum` prints them |
| `SHA256SUMS.minisig` | a minisign signature of `SHA256SUMS` (prehashed Ed25519), trusted comment `leptos-patch <id> <from> <to>` |

A changed file is carried whole; there are no binary deltas. An entry
not listed in `SHA256SUMS`, a hash that does not match, or a signature
by a key not in `/etc/patch/keys` refuses the patch. The trusted comment
names both versions, so a signature cannot be reused for another
upgrade path. Signing is the same scheme as packs (`docs/signing.md`),
with another key.

### manifest.json

```json
{
  "format": 1,
  "id": "2027.2",
  "from": "2027.1",
  "to": "2027.2",
  "title": "LeptOS 2027.2 (Bunny)",
  "description": "What changed, for the update window",
  "reboot": true,
  "os_release": { "PRETTY_NAME": "LeptOS 2027.2 (Bunny)", "VERSION_ID": "2027.2",
                  "VERSION": "2027.2 (Bunny)", "VERSION_CODENAME": "bunny" },
  "files": [
    { "path": "/bin/ls", "action": "replace", "mode": "0755", "uid": 0, "gid": 0,
      "sha256": "<new>", "size": 14216, "old_sha256": "<the 2027.1 file>" },
    { "path": "/lib/libz.so.1.4.1", "action": "add", "mode": "0755", "uid": 0, "gid": 0,
      "sha256": "...", "size": 95456 },
    { "path": "/lib/libz.so.1", "action": "link", "target": "libz.so.1.4.1" },
    { "path": "/lib/libz.so.1.4.0", "action": "remove", "old_sha256": "..." }
  ],
  "boot": [
    { "module": "kernel.elf", "action": "replace", "sha256": "...", "size": 565640, "old_sha256": "..." }
  ]
}
```

| Field | Meaning |
|---|---|
| `id` | the patch's name; the version it goes to |
| `kind` | `security`, `fix` or `other`; may be missing |
| `from`, `to` | the system must be `from` (`VERSION_ID` in `/etc/os-release`); after it, it is `to` |
| `title`, `description` | for the update window |
| `descriptions` | the description in other languages: `{ "hu": "...", "de": "..." }` (optional) |
| `reboot` | the patch changes the kernel, a boot module, `/sbin` (services), `/lib` or `/kernel`: a restart is needed for all of it to run |
| `os_release` | the lines of `/etc/os-release` that change, which the patcher writes itself; the rest of the file is left as it is |
| `files` | `add` a file that was not there; `replace` one (with its hash before, `old_sha256`); `remove` one; `link`: a symbolic link to `target` (made, or moved) |
| `boot` | the same for boot modules: `add`, `replace`, `remove` |
| `boot_order` | with `boot`: `from` and `to`, every boot module of each release in GRUB's order (`kernel.elf` first) |

A file is replaced only if its hash is still `old_sha256`. A file the
user changed refuses the patch, with the list of such files; root can
override with `--force`.

### What a patch never carries

| Path | Why |
|---|---|
| `/home`, `/tmp`, `/trash` | the users' files |
| `/etc` | configuration. A changed `/etc` file stops `mkpatch` with an error, unless the release lists it as allowed. `/etc/os-release` is not carried: its changed lines are in `os_release`. `/etc/shadow` is left out (its salts change with every build) |
| `/var` | state (the package registry, ...): a change is reported and left out |
| packs | `pkg install` updates them |

## Applying a patch: lpatch

`/sbin/lpatch` runs as root: `sudo lpatch apply k.lpatch`. `sudo` finds it
in `/sbin` and starts it in the caller's folder, so the patch's name may
be a path from there.

| Command | What |
|---|---|
| `lpatch info <file> [--lang <ll>] [--key <file.pub>]` | check it, then show what it is, as `key: value` lines (below) |
| `lpatch apply <file> [--force] [--key <file.pub>]` | check everything, then apply it. `--key`: only that key counts, not those in `/etc/patch/keys` (the Software Center gives the key of the source the patch came from) |
| `lpatch history` | the patches applied (date, id, from, to, title) and undone (`undo <id> <to> <from>`) |
| `lpatch rollback` | undo the last patch applied, from its backup |
| `lpatch recover` | finish a patch or an undo that was cut off; nothing if none was (init runs it at every boot) |
| `lpatch keys [list]` | the keys patches may be signed with, in `/etc/patch/keys` |
| `lpatch keys add <file.pub>` | trust another key (copied in as `<key id>.pub`) |
| `lpatch keys remove <key id or file>` | trust it no more |

`info` needs no root. It prints one `key: value` line each, which the
System Update window reads, then the description:

```
title: LeptOS 2027.2 (Test)
id: 2027.2
from: 2027.1
to: 2027.2
kind: other
system: 2027.1                 (" (not the version it is for)" after it, if so)
signer: 90C0DA3B82777154
key: build.pub
files: 6
bytes: 1210
boot: 0
restart: yes
description:
Fixes for the test tree.
```

`kind` is `security`, `fix` or `other` (also for a patch that does not say).
The description is the one in `descriptions` for `--lang` (`hu_HU`, then
`hu`), else the plain `description`.

`--root <dir>` works on the system tree at `<dir>` (its `/etc/os-release`,
`/etc/patch/keys` and `/var/lib/patch`): for the tests, or a system
mounted elsewhere.

`apply` runs in four phases. Nothing on the system changes before the
fourth:

1. **Check.** The zip: `mimetype` first; every entry in `SHA256SUMS`
   with a matching hash, and nothing unlisted; the signature, by a key in
   `/etc/patch/keys`, its trusted comment naming the manifest's id and
   versions; paths only where a patch may write (never `/home`, `/tmp`,
   `/trash`, `/var/lib/patch`, `/proc`, `/dev`, `/mnt`, `/apps`). Then
   the system: `VERSION_ID` is `from`; every file to replace or remove
   still has its `old_sha256` (otherwise the list, and a refusal unless
   `--force`); no half-applied patch; room for three times the new files.
   With boot modules, the boot partition too (below).
2. **Stage.** Each new file out of the zip into
   `/var/lib/patch/stage/<id>/`, its hash checked again.
3. **Back up.** What each path is now, into
   `/var/lib/patch/backup/<id>/`: the files themselves, `restore.txt`
   (each path: a file with its mode and owner, a link and its target, or
   nothing), the old `os-release` and the manifest.
4. **Commit.** The journal `/var/lib/patch/journal` first. Then each file
   is written beside its place (`<path>.lpatch-new`, synced) and renamed
   over it; links are made the same way; removals; the `os_release` lines
   (the rest of the file kept, quoting as it was); a line in
   `/var/lib/patch/history`. Then the journal and the stage go. Each step
   can be done twice without harm, which recovery relies on.

A program runs from a copy in memory (`posix_spawn` reads the whole
file), so replacing it on disk does not disturb it while it runs: the
new one runs from its next start, services from the next boot.

### Cut off: recover

If the power goes (or lpatch crashes) during phase 4, the journal stays.
The first line of `/kernel/launch.list` is `wait /sbin/lpatch recover`:
before any daemon starts, it reads the journal and runs the commit
again from the stage (each step already done is done again, harmlessly),
then removes the journal and the stage. With no journal it does nothing.
While a journal is there, `apply` refuses (exit 1) and says to run
`lpatch recover`. `rollback` undoes a patch left half done: every path
that was changed goes back as it was. Only an undo that was itself cut
off is `recover`'s alone.

Nothing is installed that is not whole: `recover` compares each staged
file, and each boot module, with its SHA-256 in the manifest, and
`rollback` each backed-up file with the one in `restore.txt`. If one
does not match, it stops, the journal stays, and the other direction is
still open. The boot partition is checked (`fsck.ext2 -p`) before it is
mounted.

Before phase 4 nothing on the system has changed, so a cut there needs
no recovery: the stage and the backup are written again by the next
`apply`.

### Undo: rollback

`lpatch rollback` undoes the last patch in the history that has not
been undone, from `/var/lib/patch/backup/<id>`. The system must be at
that patch's `to` version (exit 7 otherwise). Under its own journal
(`rollback <id>`), each path of `restore.txt` is put back as it was: the
old file with its mode and owner (written beside and renamed, as when
applying), the old link target, or nothing (a file the patch added is
removed). The `os-release` lines the patch changed get the values the
backup's copy had; the rest of the file stays. A line `undo <id> <to>
<from>` goes in the history, then the journal and the backup are
removed. Patches stack: undoing twice undoes the last two, as long as
their backups are there. A cut-off undo is finished by `recover` too.

`--stop-after <n>` stops `apply` or `rollback` after n files, as a power
cut would (for the tests).

Exit codes, for the System Update window: 0 done, 1 other, 2 contents do
not match `SHA256SUMS`, 3 not signed, 4 signed by a key not trusted, 5
bad signature, 6 signed for another patch, 7 the system is not the
version the patch is from, 8 files changed here, 9 not root, 10 not
enough room, 11 no boot partition to patch (from RAM or the ISO, a disk
from `make disk`, or no `/boot/<from>`).

### The kernel and boot modules: the boot partition

An installed disk starts from its boot partition, `LEPTBOOT`
(`docs/install.md`). Each version of LeptOS has a directory of its own
there:

```
/boot/2027.2/kernel  hello  logd  ...  modules
/boot/2027.1/kernel  hello  logd  ...  modules
/boot/grub/grub.cfg
```

The modules carry the kernel's names for them (`kernel`, not
`kernel.elf`); `modules` lists them in the order GRUB loads them, and is
written last: a directory without it is not complete. `leptinstall`
(`install`, `update`) writes the running system's version that way, with
one entry. A disk installed before has its files straight in `/boot`.

A patch with `boot` entries: while `lpatch` runs, it serves partition 3
of the system's disk (`diskpart`) and mounts it (`ext2fs`), and lets go
of it at the end. In the checks: the system must start from a disk
(`root=` on the kernel's command line, not `root=ram`), the partition
must have a `grub.cfg` with `root=` and no RAM drive, `/boot/<from>`
(or the flat files) must be there, each module to replace must have its
`old_sha256`, and every module of `to` must come from the patch or from
`from`; and there must be room. In the commit, before the `os-release`
lines:

1. A disk from before: its flat files are copied into `/boot/<from>/`.
2. `/boot/<to>/`: each module of `boot_order.to`, from the stage if the
   patch has it, otherwise from `/boot/<from>/`; then `modules`.
3. `grub.cfg` (written beside and renamed): "LeptOS <to>", the default,
   then "LeptOS <from> (previous)".
4. Everything else in `/boot` (the flat files, older versions) goes: two
   versions at most.

"Previous" starts the old kernel and boot modules only: the programs and
libraries are still the patch's until it is undone. If the new kernel
does not start, choose "previous" in GRUB's menu (three seconds), then
Undo last patch in System Update, or `sudo /sbin/lpatch rollback`: it makes `grub.cfg` start
`<from>` alone again and removes `/boot/<to>`, as well as undoing the
files. There is no automatic fallback (that would need GRUB's
environment block). A patch of programs alone does not touch the boot
partition, so the running version may start from an older one's
directory (2027.1a from `/boot/2027.1`); the next patch with boot modules
finds it by `grub.cfg`'s first entry, and "previous" and the rollback
start from it. A rollback whose `/boot/<from>` is gone (a later
boot patch replaced it) is refused with 11.

**The root volume's format.** When the new version's RatFS server is newer
than the volume, it upgrades the volume the first time it mounts it to
write (`RatFS: WARNING: volume upgraded from version 10 to 11` in the
kernel log; `ratfs_spec.md`, 11.1). From then on, older LeptOS versions,
"previous" included, refuse the root volume ("a newer LeptOS wrote this
volume"), and `lpatch rollback` cannot help: the files it restores are
still on a volume the old server cannot read. Before installing an update
whose RatFS is newer, keep a way back that does not need the old server:
an install medium, or a copy of the disk.

`--boot <dir>` puts the boot partition's files at `<dir>` (the tests).
Without it, `--root` cannot take a patch with boot modules (11).

## Making a patch

On the build machine, with the repository built:

```
make release                                # build/release/2027.1/
... change things, set VERSION_ID="2027.2" in src/drive/etc/os-release ...
make patch FROM=build/release/2027.1        # build/leptos-2027.1-to-2027.2.lpatch
```

- **`make release`** writes `build/release/<version>/`: `files.txt`, which
  lists every file, link and boot module of this build with its mode,
  owner, SHA-256 and size, and a copy of each under `files/` and `boot/`
  (about 40 MB). It lists exactly what the drive holds: the same mkratfs
  items the drive is made from (`DRIVE_ITEMS` in `mk/drive.mk`). The boot
  modules are those the boot partition holds (`mkbootdisk items`), without
  the disk images and packs. Keep a release for as long as systems run it:
  the next patch is made from it.
- **`make patch FROM=<release>`** makes a release of the current build and
  compares the two. Only what changed goes in. It is signed with
  `PATCH_KEY`. Options:

  | Variable | What |
  |---|---|
  | `PATCH_NOTES=<file>` | the description |
  | `PATCH_NOTES_LANG="hu=<file> de=<file>"` | the description in other languages (`descriptions`) |
  | `PATCH_TO=<version>` | the version it goes to, if not this build's own (for two builds of one version, as the tests do); the build's version in `PRETTY_NAME` and `VERSION` becomes it too |
  | `PATCH_KIND=security\|fix\|other` | what it is for; the Software Center shows security updates first |
  | `PATCH_ALLOW_ETC="/etc/x ..."` | `/etc` files it may carry after all |

**Between two releases**, corrections go out as 2027.1a, 2027.1b and so on:
set `VERSION_ID` to it, and make the patch from the version before
(2027.1 to 2027.1a, 2027.1a to 2027.1b). A system takes them one after
another. For the next release, make a patch from the last of them.

Two builds of the same sources are byte-identical, so a patch carries
only what the change touched: a one-line change to `echo` makes a
2.5 KB patch holding `/bin/echo` alone. The same versions twice, or
nothing changed, is refused.

A patch can be checked by hand, as a pack can:

```
unzip leptos-2027.1-to-2027.2.lpatch -d p && cd p
minisign -Vm SHA256SUMS -p patch-key.pub     # trusted comment: leptos-patch 2027.2 2027.1 2027.2
sha256sum -c SHA256SUMS
```

The tools: `tools/mkpatch/mkpatch.py` (releases and patches),
`tools/mkpatch/patchsign.c` (signs, and checks with `-V`), `mk/patch.mk`.

## The System Update window

`/bin/sysupdate` (Settings on the desktop: System Update) is the patcher
for people. Opening a `.lpatch` in Files, or `open <file>`, starts it on
that file; it is a base program, not an app, so `open` knows `.lpatch`
itself. It runs `lpatch info` as the user, and `apply`, `rollback` and
`keys` through `sudo` on a terminal of its own, so the system's password
prompt asks first and lpatch's lines show in the window. Three tabs:

- **Update**: Open patch... and what `info` says: the title, the versions
  and this system's, the signing key, the files and their size, whether a
  restart is needed, and the description in the user's language. If the
  patch cannot be applied (another version, an untrusted key, a broken
  signature) it says why in red. Apply asks first; after it, Restart now?
  (powerd).
- **History**: the patches applied and undone, newest first, and Undo last
  patch (`rollback`) while the newest line is not an undo.
- **Keys**: the trusted keys with their comments; Add key... (a `.pub`
  file) and Remove (asks first).

Keys: Tab goes to the next tab, Enter applies (on Update) or undoes the
last patch (on History), Escape closes.
The window's text is in hu, de and fr (`src/locale/sysupdate`).

## The patch key

The build signs patches with `PATCH_KEY`, by default
`~/.config/leptos/patch.key` on the build machine. The first build makes
it, as it makes the pack key (`packkey ... patch`): a minisign key with
no password, outside the repository, never committed. Its public key
goes on the drive as `/etc/patch/keys/build.pub`.

It is a key of its own, not the pack key: whoever may sign apps cannot
sign changes to the system. Keep the file: systems built on this machine
trust only patches signed with it.

## The update source

The Software Center starts with one source, `leptos`, at
<https://leptos.schoffi.hu/>. The build writes it to
`/etc/software/sources/leptos.conf` (`mk/drive.mk`), with the public halves of
the pack key as its app key and of the patch key as its system key. So the
site's list and packs must be signed with the pack key of the release, its
patches with the patch key, and the `id` in its `repo.json` must be `leptos`.

```
make update-site                                  # build/site/
make update-site SITE_PATCHES="build/leptos-2027.1-to-2027.1a.lpatch"
```

makes the folder to upload (`mk/site.mk`): the ISO's packs without the test
packs, the patches named, the signed list, and the home page
(`src/site/index.html`). The page offers the ISO once `pack_release.bat` has
made it in `release/`, and until then says that it is coming; its picture is
`release/desktop.png`, which is not in the repository. Upload `packs/` and `patches/`
first, `index.json` and `index.json.minisig` last: until then visitors have the
old list. The list is good for 90 days (`SITE_DAYS`); make and upload it anew
before they are over. The release's ISO is on the same server, beside
`index.json`: `build/site/` does not hold it, so an upload must not delete what
else is there. An app is offered as an update only if the version in its
manifest is higher.

Programs by others, which the DevKit's `ports/` builds (Clang, CMake, Python,
...), are offered too: put their packs into `release/ports/`, built with the
same pack key, or name them in `SITE_PORTS`. Build them anew for a release that
changed the C library's types. `src/site/categories` says under which heading
the Software Center shows an app. `SOURCES.txt` on the site tells where the
source code is; the licences of many of these programs ask for that.

The folders are by version: `packs/2027.1/` has the packs whose oldest LeptOS
is 2027.1, `patches/2027.1/` the patches put on 2027.1. In the list that is
each app's `"needs_os"`. It is the version the packs were built with, or
`SITE_NEEDS_OS=2027.1` if they were tried on that. An older LeptOS shows such an
app, but neither installs it nor announces it as an update.

After a release, copy its `build/site/packs/<version>` to `release/packs/`: the
next lists then offer these packs too, and each LeptOS takes the newest that
run on it. Apps made for 2027.1 run on every later 2027.x. On 2028.1 they may
not: from another year's LeptOS they come with a warning, or not at all if
`info/` names their `"last_os"` (`software-center.md` in the DevKit).

Who builds LeptOS with keys of their own needs a site of their own, or none:

```
make iso UPDATE_URL=https://example.org/leptos/
make iso UPDATE_URL=
```

**Apps that came with LeptOS** (`/apps`) are updated from there too: the
Software Center takes an app for the source's if the source's key signed it.
Patches leave packs out. On a LeptOS started from the disc they are not listed:
only root may read the packs there, and updates would be gone at the next
start.

## Tests

At boot, `patchtest` (tests pack, as root) runs `lpatch --root` on a
small system tree in `/tmp`, with patches the build made
(`tools/mkpatch/mktestpatches.py`): `good.lpatch`, signed with the
build's patch key, which the tree trusts as the drive does, and three
made to be refused, `boot.lpatch` with boot modules, and `prog.lpatch` and `later.lpatch`,
one of programs alone and one with boot modules after it. The checks: `info`;
its `key: value` lines and the Hungarian description with `--lang hu_HU`,
the plain one for `--lang fr`; a file changed inside the patch
(2), another key (4), another version (7) refused with nothing touched;
a file changed on the system refused (8), then applied with `--force`;
on a fresh tree the good patch applied: a program replaced (mode 0755),
added (its setuid bit kept) and removed, a library added with its link moved and the old one
removed, the os-release lines changed and the rest kept, the history
line, no journal or stage left, the backup holding the old files, what
each path was and the old os-release; the same patch again refused (the
system is 2027.2 now); `history`; `keys remove` and `keys add`. Then
undo: `rollback` puts every path back (contents, the removed program,
the library and its link, os-release 2027.1 with the rest kept), uses up
the backup and writes the history line; a second `rollback` has nothing
to undo; `recover` with nothing cut off does nothing. An `apply` cut off
after two files (`--stop-after 2`) leaves the journal and a half-done
system, which `apply` refuses, `rollback` undoes, and `recover` finishes
at 2027.2 with no journal or stage left; with a staged file damaged
`recover` stops, and `rollback` leads back; a `rollback` cut off after three
files is finished by `recover` back at 2027.1. Then boot modules (on a
fresh tree, `--boot` a directory laid out as a disk from before):
without a boot partition refused (11); a boot module changed refused
(8); `boot.lpatch` applied: `/boot/2027.2` with the new kernel, a module
added, one kept and one gone, `/boot/2027.1` from the flat files, the
flat files gone, `grub.cfg` with 2027.2 the default and 2027.1
"(previous)", both with `root=`; `rollback`: `grub.cfg` with 2027.1
alone, `/boot/2027.2` gone; an `apply` cut off among the boot modules
finished by `recover`; `prog.lpatch` to 2027.1a, which leaves the boot
files alone, then `later.lpatch` cut off among the boot modules, finished
by `recover` and undone by `rollback`, back to starting from
`/boot/2027.1`.

`make patch-check` runs `tools/mkpatch/patchcheck.py` on the build
machine: two small releases that differ in a program, a library and its
link, a removed program, the kernel and the version, a throwaway key,
and the patch between them. 34 checks: the release lines (files, links,
owners, boot modules); `mimetype` first, stored, at byte 38; the order of
the entries; the manifest (each action, both hashes, no `/etc`, `/var`
or `/home`, the `os_release` lines, the kernel and the restart,
`boot_order`); every
hash; the signature with its trusted comment; another key, another
upgrade path and a changed `SHA256SUMS` refused; a changed `/etc` file
stopping the patch unless allowed; the same version twice and nothing
changed refused; `--to-version` naming the new version in the title and
every os-release line; the patch's `kind`.

### A full round in a VM

Done by hand in VirtualBox (P6), as a release would be:

1. `make release` for 2027.1, and its ISO kept; installed on a SATA disk.
2. A 2027.2 build that changes `/bin/id` (one more line), `libintl.so`
   (one more string) and the kernel's banner; `make patch
   FROM=build/release/2027.1 PATCH_TO=2027.2 PATCH_NOTES=...
   PATCH_NOTES_LANG="hu=..."`: 2 files and `kernel.elf`, 210 KB.
3. On the installed system: `wget` from the host, `sysupdate
   ~/p.lpatch`, Apply, the password, Restart now: the new kernel's banner,
   `id`'s new line, os-release at 2027.2, the history line, the old
   files in `/var/lib/patch/backup/2027.2`.
4. GRUB shows "LeptOS 2027.2" and "LeptOS 2027.1 (previous)"; the
   previous entry starts the old kernel.
5. History, Undo last patch, Restart: the old kernel, `id` as before,
   os-release at 2027.1, and the undo line in the history.
