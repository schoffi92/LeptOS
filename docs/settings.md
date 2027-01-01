# Settings

**Settings** (`/bin/settings`; Super+I, or the desktop's right-click
menu) is the way
in to every settings panel. It lists the panels, each with a line on what
it sets; **Open** (or Enter) runs the chosen one. Settings steps aside
while the panel is open and comes back, with that panel selected, when it
closes.

| Panel | Program | What it sets | More |
|---|---|---|---|
| Appearance | `appearance` | the theme, colours, font; the language | `theme_format.md`, `language.md` |
| Display | `displayset` | the resolution; when the screen locks | `display.md`, `screen_lock.md` |
| Keyboard and Mouse | `inputset` | the keyboard layout; the mouse's speed and primary button | `input.md` |
| Game Controllers | `padset` | a pad shown live; each stick's dead zone, calibration, the buttons' layout, a rumble test | `gamepads.md` |
| Sound | `volumemixerdlg` | the master volume and each app's | `sound.md` |
| Sound Links | `patchbay` | which sound goes where: programs, effects, the microphone, the speakers | `sound.md` |
| Network | `netset` | the address: from the network (DHCP) or fixed; a DNS server of our own | below, `networking.md` |
| Date and Time | `timeset` | the time zone, setting the clock (by hand or from the internet), 12/24 hours | below |
| Users | `userset` | the accounts: add, remove, passwords, administrators | below |
| Disks | `diskset` | partitions: new, delete, format, mount, unmount; eject | below, `ext2.md`, `fsck.md`, `fat.md`, `usb.md`, `cdrom.md` |
| Daemons | `svcset` | the system's daemons: start, stop, restart, pause, resume; whether they start at boot; their logs | below, `daemons.md` |
| Printers | `printset` | the printers found or typed in, the usual one, a test page, the jobs | `printing.md` |
| Firewall | `fwset` | the firewall on or off, what new connections no rule matches get, logging, pings, port scans, the flood limit, the rules (per app, program or user); recent blocks | below, `firewall.md` |
| Apps | `appman` | the installed apps: start, install, remove | `manifest.md` |
| System Update | `sysupdate` | system patches, their keys | `patching.md` |
| Hardware Report | `hwreportdlg` | nothing: writes a report on the PC onto a USB stick | below, `install.md` |

Each panel is a program of its own and can be run by itself (from the
Terminal, or a desktop launcher). A panel whose program is not on the
system is not listed: `settings --list` prints the ones that are, and
the boot self-test runs it.

## The files

What the panels change for the whole system lives in `/etc`. Root owns
those files: everyone may read them except `/etc/shadow`, and only the
tools write them, through sudo.

| File | What it holds | Written by | Read by |
|---|---|---|---|
| `/etc/network` | DHCP or a fixed address; router, DNS | `netcfg` (Network) | `netd`, at boot and on `netcfg reload` |
| `/etc/hostname` | the computer's name | `hostname` (Network) | `uname`, `gethostname`, the greeter (`$HOSTNAME`), `netd` |
| `/etc/timezone` | the system's time zone | `timezone` (Date and Time) | the clocks, the greeter (`TZ` at login), `date` |
| `/etc/timesync` | whether and from where the clock is set | by hand | `timesync` |
| `/var/lib/timesync/status` | the last time the clock was set, and how | `timesync` | Date and Time, `timesync -s` |
| `/etc/passwd`, `/etc/group` | the accounts; the administrators (`wheel`), who may have virtual machines (`virt`) and link sound nodes (`audio`) | `useradd`, `userdel`, `usermod` (Users) | everyone |
| `/etc/shadow` | the password hashes (0600) | `passwd`, `useradd`, the sudo service (your own) | the greeter, the lock screen, the sudo service |
| `/etc/firewall.conf` | the firewall's settings and rules | `fw` (Firewall) | `netd`, at start and on `fw reload` |
| `/etc/daemons/*.conf` | the daemons, and whether they start at boot | `daemon` (Daemons), `pkg` | `svcd`, at boot and on `daemon reload` |
| `/etc/audio.conf` | the speaker protection's switch (docs/sound.md) | `soundctl protect` | `audiod`, when it starts |
| `/etc/virt.conf` | how much memory virtual machines may have (docs/virtual-machines.md) | by hand | `virtd`, whenever a program asks for one |
| the partition tables | the disks' partitions | `disks` (Disks) | `diskpart`, at boot and for a new one |

What a user sets for themselves (the look, the language, 12 or 24 hours,
the keyboard and mouse, the screen, game pads, printers) is in their
`~/.config`: `appearance`, `locale`, `input`, `display`, `gamepads`,
`printers`. Nobody else's settings change, and no password is asked.

## How a panel is made

A panel shows the state and lets the user change it. A change that only
concerns the user (their look, their keyboard) is saved in their
`~/.config`. A change to the whole system (the network, the clock, the
users, the disks) is made by a command-line tool run as root through the
sudo service: the panel runs the tool, the service asks for the user's
password on the trusted prompt (users in the group `wheel`), and the tool
does the work and checks it. The same tools work from the Terminal, with
`sudo`.

A POSIX panel runs its root command with `root_run` (`lib/rootrun.h`).
`/bin/sudo` needs a terminal, so `root_run` opens a pseudo-terminal of its
own, runs `sudo` on it and collects what the command writes. `sudo` ends
with the command's exit code, but also with 1 when it refuses to run it.
So each tool ends with a line that says it succeeded (`timeset: done`),
and the panel looks for it. When the line is missing, the panel shows
everything the command said.

A panel gathers all of a change into one root command, so the user types
the password once per OK. The Date and Time panel runs `timeset --apply
--zone ... --auto ... --set ...`.

To add a panel, add its program to the table in
`src/user/apps/settings/settings.c` (icon, program, title, description)
and an icon to `mk/assets.mk`.

## Network

The panel (`netset`) shows the connection now: whether the cable is in,
the address and where it came from (lent by DHCP, for how long; or
fixed), the router, the DNS server and the card's hardware address.

Below are the settings of `/etc/network`, and the name:

- **Computer name**: what the network calls this computer (`/etc/hostname`;
  `networking.md`, "The computer's name");
- **The address**: from the network (DHCP), or fixed, set by hand;
- **Address**: a fixed address with the network's size (`192.168.1.20/24`,
  or `/255.255.255.0`);
- **Router**: where everything off the local network goes;
- **DNS server**: who turns names into addresses. Empty with DHCP: the one
  the network names.

With DHCP, the fields start out holding what the network lent now, so
switching to fixed keeps the same address. A setting that cannot work
(a router off the address's network, an address that names the network
itself) is refused before anything changes. On OK the panel runs
`netcfg dhcp ...` or `netcfg static ...` through sudo, `hostname NAME` for
a new name, or both with one password; netd uses the new settings at once.

## Date and Time

The panel (`timeset`) shows:

- the time now, in the system's zone;
- every zone with its offset now, and a search box ("buda" finds
  Europe/Budapest);
- "Set the time automatically from the internet" (`timesync`), with how
  its last try went;
- "Set the date and time by hand", with the date and the time;
- "Clock shows": the language's way, 12 hours or 24 hours.

On OK, the clock's hours are saved in the user's own settings. The zone,
automatic time and the clock need root: they go to the time tools in one
`timeset --apply`, through sudo. Turning automatic time on sets the clock at
once. A date set by hand needs automatic time off, or the service would
soon set the clock back. **Set from the internet now** runs `timesync -q`
as root and shows what it said.

### The time zone

The real-time clock keeps UTC. The system's time zone is a line in
`/etc/timezone` (`Europe/Budapest`; UTC if the file is missing), set by
root with the `timezone` command:

```
$ timezone -l budapest
Europe/Budapest                  UTC+01:00 CET
$ sudo timezone Europe/Budapest
The time zone is now Europe/Budapest (CET, UTC+01:00).
```

LeptOS knows 419 zones: one at least for every country, from IANA's time
zone database. `/usr/share/zoneinfo/zones.txt` gives each one's rule in
the form the C library takes in `TZ`:

```
Europe/Budapest CET-1CEST,M3.5.0,M10.5.0/3
Australia/Sydney AEST-10AEDT,M10.1.0,M4.1.0/3
Asia/Kolkata IST-5:30
```

`CET-1CEST,M3.5.0,M10.5.0/3`: standard time is called CET and is one hour
east of UTC (POSIX counts westward, so the sign is turned round). Summer
time is called CEST and is an hour ahead of that. It starts in month 3,
week 5 (the last), on day 0 (Sunday), at 2:00 (the default), and ends on
the last Sunday of October at 3:00. A rule without a comma has no summer
time. Only today's rules are kept, not a zone's history, so a date from
long ago may show with today's offset.

Who follows the zone:

- **The clocks on the screen**: the tray, Clock and the lock screen
  (`lib/tzclock.c`). They read the zone again every 30 seconds, so a change
  shows within half a minute.
- **POSIX programs** (`date`, `ls -l`, Lua's `os.date`): through `TZ`, which
  the login sets to the zone's rule. They see a change from the next
  login. A program run without `TZ` (from `launch.list`, say) has UTC, but
  `date` reads `/etc/timezone` itself.
- newlib cannot read a change time below 0, as in Greenland's
  `M3.5.0/-1` ("an hour before Sunday begins"). For `TZ` such a time
  becomes 0 (`tz_libc_rule`), so that one change comes an hour late in
  POSIX programs. The clocks on the screen use the exact rule.

The boot self-test `tztest` checks every zone. newlib's `localtime` and
`lib/tz.c` must agree on each one at about 260 moments over three years.

**A new tzdata.** IANA publishes a few releases a year, when a country
changes its rules. To take one in, unpack `tzdata-<version>.tar.gz` from
https://data.iana.org/time-zones/ and run (on Linux; the host's `zic` compiles
it):

```
tools/mkzones.sh <the unpacked folder> > src/zoneinfo/zones.txt
```

Then commit the new table: the build only copies it. Its first lines name
the version.

### Setting the clock

The battery-backed clock (the CMOS chip) keeps UTC. The `rtc` driver reads
it once, at the start. It waits for the chip's second to change, so it
knows the moment to a millisecond. From then on it keeps the time as an
epoch, the moment the machine started, plus the kernel's time since boot
(`rat/rtc.h`). So the time never drifts from the kernel's clock and only
jumps when someone sets it.

Root sets it with `date -s`, in the time zone (or in UTC with `-u`):

```
$ sudo date -s '2026-12-18 14:30'
$ sudo date -s 14:30:05             (today)
$ sudo date -u -s '2026-12-18 13:30'
$ sudo date -s @1797600000          (seconds since 1970)
```

Programs set it with `clock_settime(CLOCK_REALTIME)` or `settimeofday`.
These send the driver an `RTC_SET` request, which it takes only from root.
The new time counts at once. The chip is written at the next whole second,
so the next boot starts from it. The chip keeps two digits of the year, so
only 2000-2099 can be set.

The new time reaches every program within two seconds: POSIX programs ask
the driver for the epoch again when theirs is two seconds old. The clocks
on the screen ask every second.

### Setting the clock from the internet

`timesync` asks a time server for the time (SNTP, the simple form of NTP,
on UDP port 123) and sets the clock from the answer. It starts at boot,
once `netd` is up. It sets the clock at once, and again every hour.
`/etc/timesync` says whether and from where:

```
enabled=yes
server=pool.ntp.org
server=time.cloudflare.com
interval=3600
```

The servers are tried in order until one answers. Until the network is up
and a server answers, the service tries again after 15 seconds, then 30,
60 and so on, up to the interval. It reads the file every minute, so
turning it off or on takes effect within a minute.

One exchange gives four times: T1, when we send; T2 and T3, when the
server received the request and when it answered (both in the answer);
and T4, when the answer came. Our clock is `((T2 - T1) + (T3 - T4)) / 2`
behind the server's. The round trip `(T4 - T1) - (T3 - T2)` says how far
to trust that. Of three exchanges the one with the shortest round trip
counts. An offset under 50 ms is left alone. A larger one sets the clock
at once: there is no slow drift towards the right time. The request's
transmit time is a random number that the answer must echo, so a forged
answer from someone who did not see the request is refused. A server
that answers "go away" (a kiss of death: `RATE`, `DENY`) is not asked
again in that round.

```
$ timesync -n
pool.ntp.org (195.111.92.55, stratum 2): 2026-12-18 05:31:51 CET; our clock is 0.017 s ahead (round trip 20 ms)
$ sudo timesync -q
timesync: the clock was 3595.053 s ahead; set from pool.ntp.org (195.111.92.55)
$ timesync -s
time=1797568273
result=set
server=pool.ntp.org
...
```

The last result is kept in `/var/lib/timesync/status`. The Date and Time
panel shows it.

### 12 or 24 hours

How the clock counts hours belongs to the language (en_US 3:04 PM, the
others 15:04). A user can choose the other way with `HOURS=12` or
`HOURS=24` in `~/.config/locale` (`localization.md`). The clocks on the
screen follow it at once, and the lock screen shows the locked user's
choice.

## Users

The panel (`userset`) lists the people with accounts on this computer
(uid 1000 and up) and marks the administrators and you. Its buttons:

- **Add...**: a name (to log in with), a full name (shown on the login
  screen), the password twice, and whether they are an administrator;
- **Remove...**: the account, and if asked their home folder;
- **Set password...**: someone's new password, typed twice;
- **Make administrator** / **Not an administrator**.

An administrator is a member of the group `wheel`: `sudo` lets them run
programs as root. Each change asks for your password and needs you to be
one. Your own password is the exception: anyone may change theirs, as
below. Nobody removes their own account here, and the last administrator
stays one, or nobody could use `sudo` any more.

### The files

```
/etc/passwd   jack:x:1000:100:A user of LeptOS:/home/jack:/bin/sh
/etc/group    wheel:x:10:jack
/etc/shadow   jack:pbkdf2-sha256$100000$<salt>$<hash>     (root only, 0600)
```

A person's account has a uid from 1000 up, the group `users` (100) and the
home `/home/<name>`. `/etc/shadow` holds a PBKDF2-HMAC-SHA256 hash of each
password, with a random salt of its own. `name:!` is a locked account,
which no password opens; the login screen leaves those out. A name is 1 to
31 of a-z, 0-9, `_` and `-`, starting with a letter or `_`.

A new home is a copy of `/etc/skel`: the folders and the desktop's icons
that everyone starts with. Root may change what is in it; homes that exist
stay as they are. `autologin=NAME` in `/etc/login.conf` logs that person in
at the start without asking; only the installer disc has it. A new system's
first account is made at its first start (`install.md`).

`lib/users.c` makes every change. It writes a whole new file beside the
old one and renames it over it, so a reader never sees half a file. A
change that touches several files first checks that all of it fits, then
writes shadow, group and passwd in that order: an account appears when its
passwd line does. The files may hold 4 KiB each, which is what the login
screen and the sudo service read, and there may be 16 people's accounts.

### The commands

```
$ sudo useradd -a -p anna Anna Kovacs    (-a: an administrator; -p: the password, twice)
$ sudo usermod -A anna                   (-a: an administrator, -A: not any more)
$ sudo passwd anna                       (anna's new password, twice)
$ sudo passwd -l anna                    (locked)
$ sudo userdel -r anna                   (-r: their home too, if it is /home/anna)
$ passwd                                 (your own: see below)
```

`useradd --stdin` and `passwd --stdin NAME` take the password from one line
of input. The panel uses them: it types the password on the command's own
terminal, with echo off, so the password never appears in the command line
that sudo's prompt, its log and `ps` show. Each command ends with a line
saying it is done (`useradd: done`).

**Your own password.** Only root may write `/etc/shadow`, and `passwd` is
not a set-user-ID program (LeptOS has them now, but a service that asks on
the trusted prompt is safer). So `passwd`, run by you, hands the new password to the
sudo service (`SUDO_PASSWD` in `rat/sudo.h`). The service asks for your
current password on the display server's trusted prompt, as for `sudo`,
and writes the new hash itself. It changes only the caller's own password,
so you need not be in `wheel`. A locked account has no current password to
type: an administrator sets it.

The boot test `usertest` runs the commands on a test account and checks
the files after each step, including the refusals: a taken name, a wrong
name, removing root, and the last administrator.

## Disks

The panel (`diskset`) lists the disks, their partitions with what is on
them and where each is mounted, and each disk's free space. Its buttons:

- **New partition...**: on the chosen disk, in its biggest free space: a
  size in MiB (empty: all of it), ext2, RatFS, FAT, exFAT or nothing, and
  a label (ext2 and FAT). It is formatted and mounted at once.
- **Delete...**: a partition nothing uses. Everything on it is lost.
- **Format...**: an empty ext2, RatFS, FAT or exFAT on a partition nothing
  uses.
- **Mount** / **Unmount**: under `/mnt`, and back.
- **Eject**: a USB stick, or the disc in a CD/DVD drive, unmounted and
  safe to take out. No password: the user at the screen may eject.
- **Read the disks...**: see below.

Reading a disk's sectors takes root, because they hold every file on it
whatever the files' own permissions say (`/etc/shadow` too). So for an
ordinary user the panel shows the disks' sizes and the mounted volumes
only. An administrator's panel reads the disks through sudo when it
opens, which asks for the password once, as the installer does; if
that is cancelled, **Read the disks...** asks again. Every change asks
for the password too.

### What stays

The system's partitions are never changed: the root, an EFI system or
BIOS boot partition, the installer's boot partition (ext2 labelled
`LEPTBOOT`, with GRUB and the kernel), and whatever is mounted at `/`. Nor is anything that
is mounted or in use. "In use" means a filesystem server or a checker
holds the device's claim (`BLOCK_CLAIM`, `fsck.md`). Unmount a volume
before deleting or formatting its partition.

### Names

A disk is a whole drive's block device. `disk` is the system's disk
(SATA or NVMe), also known by its own name. Every disk has one:
`sata0` to `sata7` and `nvme0` to `nvme3`, numbered in the order the
kernel found them; those that are not the system's appear under it. `parts`
is the boot image's test disk. A partition is served as a block device
of its own by `diskpart`:

| Disk | Partition n |
|---|---|
| `disk` | `disk<n>` (`disk1` the root, `disk2` `/mnt/data`) |
| `parts` | `part<n>` |
| any other | `<disk>p<n>` (`sata0p1`, `nvme0p3`, `usb0p1`) |

USB sticks, disks and card slots are `usb0`..`usb7` (`usb.md`). CD/DVD
drives are `cd0`..`cd3` on SATA and `cd4`..`cd7` on USB; a disc has no
partitions (`cdrom.md`).

A volume is mounted at `/mnt/<label>` (ext2 or FAT with a label, a
disc's volume id), else `/mnt/<uuid>` or `/mnt/<device>`. RatFS has no
label: it is always `/mnt/<device>`. A stick or a disc is mounted when
it comes, and the desktop offers to open it in Files.

### The command

```
$ disks                                (the disks; as root with the partitions)
$ sudo disks
disk  1 GiB  GPT  (the system's disk)
   1 disk1      637 MiB root  ratfs             / system
   2 disk2      100 MiB data  ext2  "data"      /mnt/data
   3 disk3      256 MiB boot  ext2  "LEPTBOOT"   system unserved
   4 disk4      128 MiB esp   -                  system unserved
   5 disk5        1 MiB bios  -                  system unserved
     free      1004 KiB
$ sudo disks new sata0 2G ext2 photos  (a partition, formatted, at /mnt/photos)
$ sudo disks new sata0 rest            (all of the free space, left empty)
$ sudo disks format sata0p2 ratfs      (an empty RatFS: what was there is lost)
$ sudo disks mount sata0p2             (checked first: fsck -p, as at boot)
$ sudo disks unmount /mnt/photos
$ sudo disks delete sata0 1
```

A size is bytes or `100M`, `2G`, `512K`; `rest` is all of the biggest free
space. Each change ends with `disks: done`, and `-p` (first) prints the
list in tab-separated lines, after a change too, which the panel reads.

**A new partition.** A disk with no table gets a GPT. On an MBR disk, a
free one of the four entries is used, type 0x83, below 2 TiB. On a GPT,
the first empty entry gets the Linux data type and a GUID of its own. A
partition starts on a 1 MiB boundary (4 KiB on disks under 128 MiB). The
table is rewritten while `disks` holds the whole disk's claim, and only
the new entry changes. Then `diskpart` serves it, `mkfs.ext2` or
`mkfs.ratfs -j` formats it, and its server mounts it.

**Unmounting** asks the volume's server to stop (`FS_SHUTDOWN`,
`rat/fs.h`). The server refuses while a program has a file open there.
Otherwise it marks the volume clean, removes its mount, gives up the
device's claim and ends, so the next mount needs no check. The root
filesystem never stops.

**Which device a volume is on**: each server answers `FS_STATFS` with
`ratfs disk1` or `ext2 part2`. `disks` matches those to the partitions.

The boot test `disktest` runs the command on the test disk's partition
4: a new ext2 partition, a file on it, unmount and mount again, a RatFS
in the rest, delete, format. It also checks the refusals: deleting or
formatting while mounted, unmounting with a file open, a label on RatFS,
the root, `/`.

## Daemons

The Daemons panel (`svcset`) lists the daemons in `/etc/daemons`,
each with its state (and pid), whether it starts at boot and what it runs.
**Start**, **Stop**, **Restart**, **Pause** and **Resume** act on the
chosen one; **Start at boot: on/off** switches its `enable`; **Show the
log...** shows the last 60 lines of its log; **Refresh** reads the list
again. Pause is offered only for a running daemon, Resume only for a
paused one.

Every change and the log are root's: the panel runs `/bin/daemon`
through sudo, so each asks for your password on the trusted prompt, and
only members of `wheel` can do them. The same is `daemon` in the
Terminal (`daemons.md`).

## Firewall

The Firewall panel (`fwset`) shows the firewall's settings and its rules,
each with how many times it has decided since netd took it. **The
firewall is on**, what happens to **new connections from outside** and
**from this computer** that no rule matches (allow, drop silently,
reject), **write blocked connections to the system log**, **answer pings
that no rule decides about**, **notice port scans, and tell me** (a
notification) and **new connections a second from one computer** (the
flood limit, 0 for none) are the file's first lines. **Add...** puts a new
rule after the chosen one (what to do, coming in or going out, the
protocol, the other computer's address or network, the port or range, the
ICMP message, and whose connections: any program's, an app's, chosen from
those installed, a program file's or a user's); **Edit...**,
**Remove**, **Move up** and **Move down** change the chosen one; the
first rule that matches decides. **Recent blocks...** lists the last 32
connections blocked (with the program, for those from here), and anyone
may look at them and at the rules. While connections were blocked in the
last 5 minutes, the tray shows `fw N`; a click on it opens this panel.

Changes stay in the window until **Apply**, which writes them to a file
in your home folder and runs `fw apply` with it through sudo: one
password prompt, administrators only. Closing with changes not applied
asks whether to apply them. The same is `fw` in the Terminal
(`commands.md`, `firewall.md`).

## Hardware Report

For a PC that LeptOS does not work well on. The panel says what the report
holds, asks for a USB stick with a FAT volume, and runs `sudo
/sbin/hwreport`, which asks for an administrator's password. Then it says
which folder on the stick has the report. Eject the stick before you pull
it out.

The report is the `hwreport` command's (`commands.md`). It holds the
firmware's memory map, every PCI device with the LeptOS driver that takes
it (or why none does), the processor's features, the ACPI tables as files,
the kernel log and any crash records. That is what a developer needs to
see why a driver is missing or a boot goes wrong. `install.md`, "Trying a
real PC", says what to do with it.
