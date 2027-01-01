# Upgrading an installed LeptOS from a disc

A newer LeptOS's disc (or USB stick) can turn the LeptOS installed on a
disk into its own version: the programs, the libraries, the kernel and
boot files, the apps, and the version of the filesystem, RatFS. The
users, their files, installed apps and changed settings stay.

For one step between two versions there is also a system patch
([patching.md](patching.md)), applied while LeptOS runs. The disc needs no
patch, works from any older version, and also raises RatFS.

## How

1. **Copy what matters first.** There is no way back: once RatFS has the
   new version, the older LeptOS can no longer read the disk.
2. Start the computer from the disc and choose **LeptOS System Patcher
   (upgrade an installed LeptOS)**. LeptOS runs from memory; the disks are
   not used.
3. The window lists the LeptOS systems on the SATA and NVMe disks. Choose
   one, then **Upgrade**. The language can be changed at the bottom left.
4. When it says it is done, take the disc out and press **Restart**.

If the power goes, or something fails, start the upgrade again from the
disc: what is done already is passed over. Until then the disk may not
start, but the files on it are safe. The window says why it stopped.

**Log in** leaves the window for the login screen of the disc's system.
There, `sudo /sbin/sysupgrade list` and `sudo /sbin/sysupgrade run sata0`
do the same in a terminal.

A system can be refused: `newer` than the disc; without a boot partition
(very old, or on a disk too small for one), which has to be installed
anew ([install.md](install.md)); or in use, when the disc was not started
with the System Patcher or "from RAM" entry.

## What happens to each file

Every LeptOS carries a list of its own files with their SHA-256:
`/usr/share/system/files.txt` (made with the drive,
`tools/mkpatch/filelist.py`). With the installed system's list and the
disc's, the upgrade knows what was changed on the computer:

| Where | What |
|---|---|
| programs, libraries, `/usr`, `/kernel` | replaced if they differ. One changed by hand, or one of your own where a new one goes, is kept in `/var/lib/patch/changed` |
| ... files the new system has no more | removed, unless changed by hand |
| `/etc`, nobody changed it | replaced |
| `/etc`, changed on the computer | stays; the new one is put beside it as `<file>.new`, if the system's own changed too |
| `/etc`, deleted on the computer | stays away |
| `/etc/passwd`, `group`, `shadow` | the system users and groups (below id 1000) that are missing are added, locked and without members |
| `/etc/hostname`, `/etc/machine-id` | stay |
| `/home`, `/tmp`, `/trash`, `/var` | stay |
| installed apps | renewed from the disc if it has the same or a newer version, correctly signed. Others stay, and so does one that cannot be renewed (the upgrade says so and goes on) |

An installed system without a list (from before 2026-12-30) is upgraded
too, but its changed files cannot be told apart: programs are replaced,
and every `/etc` file that differs stays, with the new one beside it.

What the upgrade said, with every file that had been changed, is in
`/var/lib/patch/upgrade.log` on the upgraded system.

The upgrade stands in the patch history (`lpatch history`), and the
patches applied before it can no longer be undone: their backups are
removed, which also makes room.

## The other entries of the disc

The entry "LeptOS" uses the root of an installed LeptOS it finds. If that
one has an older RatFS, the disk is now **left alone** and the disc's
system runs from memory; a message on its desktop says so. (Before, just starting
the disc raised the RatFS, and the installed system no longer started.)

`leptinstall install` and `leptinstall update` write only the boot files
of a disk that has LeptOS already, and refuse if its root is another
version than the disc's: a kernel must fit the programs it starts.

## Inside

`/sbin/sysupgrade` (`src/user/apps/sysupgrade`) does the work,
`/sbin/syspatcher` is the window. The menu entry starts the kernel with
`root=ram patcher`; the greeter then starts the window as root in place
of the login screen. In order:

1. Look at the volume without mounting it (`lib/ratfs`): versions, state.
2. Check it (`fsck.ratfs -p`) and mount it: this raises its RatFS.
3. Compare every file with both lists; stop if there is no room, the
   apps and the old patches' backups counted.
4. `/var/lib/patch/upgrading` marks the start. Each file is written beside
   its place and renamed. Last, `/etc/os-release` and the list.
5. The apps, each checked with `pkg verify`.
6. The boot partition and GRUB: `leptinstall update <disk> --upgraded`.
7. The mark goes, and the history gets its line.

`patchtest` checks the rules for the files at every boot test, on two
small trees (`sysupgrade --tree <new> <old>`).
