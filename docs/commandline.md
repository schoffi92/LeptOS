# The commands of LeptOS

Every command LeptOS 2027.1 has in a terminal, by what it is for. How to
use them: [commands.md](commands.md); the shell's language and its
built-in commands: [shell.md](shell.md).

| Group | Commands |
|---|---|
| Built into the shell | `:` `.` `source` `[` `test` `cd` `pwd` `exit` `echo` `printf` `true` `false` `export` `local` `unset` `set` `shift` `break` `continue` `return` `eval` `exec` `read` `umask` `type` `command` `getopts` `jobs` `fg` `bg` `wait` `kill` `trap` `help` |
| Files | `ls` `cp` `mv` `rm` `mkdir` `rmdir` `mkfifo` `touch` `ln` `chmod` `chown` `stat` `find` `du` `df` `install` `basename` `dirname` `trash` `open` |
| Reading and text | `cat` `less` `head` `tail` `grep` `sed` `awk` `sort` `uniq` `wc` `cut` `tr` `tee` `nl` `seq` `xargs` `diff` `patch` `cmp` `sha256sum` |
| Archives | `tar` `cpio` `gzip` `gunzip` `zcat` `bzip2` `bunzip2` `bzcat` `xz` `unxz` `xzcat` `zip` `unzip` |
| Disks | `disks` `fsinfo` `mount` `umount` `mkfs.ext2` `mkfs.ratfs` `mkfs.fat` `mkiso` `burn` |
| System | `ps` `kill` `sleep` `env` `which` `uname` `hostname` `date` `timezone` `timesync` `daemon` `logview` `clear` `poweroff` `reboot` |
| Users | `id` `whoami` `sudo` `passwd` `useradd` `userdel` `usermod` |
| Network | `ping` `ifconfig` `netcfg` `netstat` `arp` `nslookup` `traceroute` `telnet` `nc` `wget` `curl` `fw` |
| Desktop, sound, devices | `clip` `screenshot` `wndls` `notify` `soundctl` `record` `pads` `lp` `glinfo` `fontbake` |
| Apps and packs | `pkg` `applaunch` `mkpack` `scpt` (needs the DevKit's Software Center) |
| Programming | `sh` `lua` `tcc` `cc` `leptos-cc` `ar` `ranlib` `strip` `pkg-config` `git` `devkit` |
| Keys and encryption | `minisign` `age` `age-keygen` `ssh-keygen` |
| Pictures, sound, video | `ffmpeg` `ffprobe` |
| For root, in `/sbin` | `leptinstall` `lpatch` `sysupgrade` `diskpart` `fsck.ratfs` `fsck.ext2` `hwreport` `crashsave` |

`echo`, `printf`, `true`, `false` and `kill` are also programs in `/bin`,
for scripts and programs that start them without the shell.

## Started by the desktop or the system

These are in the same folders, but nobody usually types them:

| Where | Programs |
|---|---|
| `/bin`: windows, and what belongs to the desktop | `appearance` `appman` `clipd` `deskedit` `desktop` `diskset` `displayset` `edit` `filedlg` `filer` `formdlg` `fwset` `games` `hello` `hwreportdlg` `inputbox` `inputset` `installer` `msgbox` `netset` `notifyd` `padset` `patchbay` `pimd` `printd` `printset` `props` `runas` `settings` `svcset` `sysupdate` `terminal` `timeset` `tray` `userset` `volumemixerdlg` |
| `/sbin`: services and their helpers | `audiod` `audnull` `ext2fs` `fatfs` `fs` `greeter` `imgdev` `isofs` `netd` `packfs` `powerd` `regd` `satacd` `sudod` `svcd` `syspatcher` `usbstor` `virtd` |

Apps from packs are started with `applaunch NAME` (`applaunch links`), and
`pkg list` shows which there are.
