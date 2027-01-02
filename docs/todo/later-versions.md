# Planned for later versions

| Version | |
|---|---|
| 2027.1a | **the C++ library on the ISO**; more child processes, open files and network connections; the SATA driver's flush; a trash for each user |
| 2027.1b | **Wi-Fi through USB adapters**; `epoll`; TRIM |
| 2027.1c | **memory and locks shared between programs**; the Drosophila Scheduler: commands at a set time |
| 2027.1d | **local sockets** (`AF_UNIX`) |
| 2027.1e | **shared writable file mappings** |
| 2027.1f | names of computers: `/etc/hosts`, and more to choose for DNS |
| 2027.2 | **POSIX.1-1996** |
| 2027.2a | **RatFS 0.12**: a journal for all metadata, label, UUID, space for root, checksums, hard links; a full disk; the trash's size and emptying; finding duplicate files |
| 2027.2b | **RAID 0, RAID 1 and RAID 10** |
| 2027.2c | **Bluetooth through USB adapters** |
| 2027.2d | **An ACPI interpreter**; the power button of laptops |
| 2027.2e | **Touchpads on I2C**; gestures on PS/2 touchpads; a Touchpad page in Settings |
| 2027.2f | **Built-in Wi-Fi: Intel**; the aeroplane key; networks with a login page |
| 2027.2g | **Battery, lid and brightness**; the sound moves between loudspeakers and headphones |
| 2027.2h | **Saving power**; power profiles in the tray |
| 2027.2i | **Sleep (S3)**; what closing the lid does, in Settings |
| 2027.2j | **Sleep on newer laptops (S0ix)** |
| 2027.2k | **Scaling for sharp screens** |
| 2027.2l | **Several screens**; the screen key (Super+P) |
| 2027.2m | **Disk encryption** |
| 2027.2n | **Built-in Wi-Fi: Realtek, MediaTek** |
| 2027.2o | **Built-in sound of newer laptops**; a key that mutes the microphone |
| 2027.2p | **Webcams**; the Camera app; the tray shows who watches |
| 2027.2q | **USB-C docks and network over USB** |
| 2027.2r | **AMD graphics** |
| 2027.2s | **Card readers and eMMC** |
| 2027.2t | **Touchscreens and pens**; a keyboard on the screen |
| 2027.2u | **Secure Boot** |
| 2027.2v | **VPN (WireGuard)** |
| 2027.2w to 2027.2z | free: for what the trials on laptops show |
| 2027.3 | **real hardware**: LeptOS on real PCs; RatFS 1.0 |
| 2027.4 | **POSIX.1-2001** |
| 2027.8 | POSIX.1-2008; a swap partition for hibernation and fast boot |

**Bold** is a version's large change. Decided on 1 January 2027: a version has
one large change at most. What is next to it is small, or of medium size.

## For every 2027.x: apps made for 2027.1 keep running

Decided on 2 January 2027: an app made for 2027.1 runs on every later 2027.x,
as it is: not built again, not packed again. New things are added beside the
old ones. So these stay as they are in 2027.1, or only grow:

- **System calls**: numbers, arguments, results, and the structures in
  `rat/abi.h`. A longer structure needs a new call, or its size in the call.
- **The system's services** (files, display, sound, network, input and the
  rest): their messages. Static programs have the 2027.1 side built in.
- **The libraries in `/lib`**: functions, structures, constants. An
  incompatible change gets a new soname, and the old library stays on the
  system beside it (`docs/shared_libraries.md`, "Versions"). That goes for
  other projects' libraries too, when a new release of theirs comes in.
- **The C library's types**: `struct stat`, `time_t`, `sigset_t`, `fd_set`,
  `pthread_mutex_t` and so on. POSIX 1996, 2001 and 2008 must fit in.
- **Lua**: the language's version (5.x) and the functions of our modules.
- **Packs**: the manifest's fields, signatures, the folders an app finds its
  files and settings in, and the commands scripts use, with their options.

- [ ] **Keep the 2027.1 devkit and packs** made with it: C, C++, Lua, static
      and shared, with a window, sound, network, threads; some of the DevKit's
      ports, clang among them.
- [ ] **A test for each release**: these packs, unchanged, are installed and
      run on it. One that fails holds the release back.
- [ ] **A check while building**: the sizes of public structures, the call
      numbers and the libraries' functions against a list from 2027.1.

The exception is a security hole that cannot be closed otherwise; the release
notes then name what stops working.

## 2027.1a and 2027.1b: disks and SSDs

- [ ] **SATA flush** (2027.1a). No flush was found in `ahcid`: check, and
      have the disk write out its own cache when data must be safe, or a
      power cut loses what LeptOS took for saved. `nvmed` flushes after
      every write.
- [ ] **TRIM** (2027.1b): tell an SSD which blocks are free (SATA, NVMe), by
      a command run now and then rather than at every delete.

Which physical block is written is the SSD's own work (wear levelling), not
the file system's.

## 2027.1a: a trash for each user

- [ ] **Each user has a trash of their own, on each disk.** Today there is
      one, `/trash`, on the system's disk: a file deleted on another disk is
      copied there first, and is not deleted when there is no room for it.

## 2027.1a to 2027.1e: what a browser needs first

From [browser.md](browser.md), "Needed first", from the smallest to the
largest. Many other programs need the same (`posix.md`, "What is missing").

- [ ] **2027.1a, small: more child processes** for one program: 64 today
      (`PROCESS_MAX_CHILDREN`), and 256 for all of a user's.
- [ ] **2027.1a, small: more open files** in one program: 32 today
      (`MAX_FDS`); 1024, and `select` with it.
- [ ] **2027.1a, small: more network connections**: 16 for all programs
      together today (`CONNS` in `netd`); 256 or more, with memory taken only
      when one is used.
- [ ] **2027.1b, medium: `epoll`**, and `eventfd` and `timerfd`, which are
      used with it.
- [ ] **2027.1c, large: memory and locks shared between any processes**:
      `shm_open`, futexes that work between processes, then
      `PTHREAD_PROCESS_SHARED` and `sem_open`. They are part of POSIX.1-1996,
      so 2027.2 has less to do.
- [ ] **2027.1d, large: local sockets** (`AF_UNIX`): a service, names in the
      file system, `socketpair`; then passing descriptors to another program
      (`SCM_RIGHTS`), shared memory among them (hence after 2027.1c).
- [ ] **2027.1e, large: `mmap` of a file with `MAP_SHARED` and `PROT_WRITE`**,
      and `msync`: the kernel and the file servers keep the pages in step.

After 2027.1e a native port of WebKit or another browser can begin; it is a
project of its own and has no version yet. Firefox in the Linux app (the
DevKit) needs none of it but more connections.

## 2027.1a: the C++ library on the ISO

LLVM's libc++ (with libc++abi and libunwind) is a port of the DevKit today,
linked into every C++ program. It moves into LeptOS's own build and onto the
ISO.

- [ ] **The source** goes to `third_party/`, with its patch and its licence
      (Apache 2.0 with the LLVM exception); the public repository fetches it.
- [ ] **A shared library** in `/lib`, built as position-independent code.
      Programs get smaller, and a fix reaches all of them at once.
- [ ] **Exceptions through shared libraries**: libunwind finds the tables in
      the program only, so LeptOS needs `dl_iterate_phdr` (libc and `ld.so`).
      Then packs can have libraries written in C++ as well.
- [ ] **The devkit** gets the headers and the library from LeptOS, as it does
      the C libraries; its port goes, and `leptos-c++` links the shared one.
      `-static-libc++` stays possible.
- [ ] **A boot test**: exceptions, also through a library; threads,
      `thread_local`, iostreams, `<filesystem>`.
- [ ] The DevKit's C++ ports built again with it. Those built before keep
      working: the library is inside them.

To settle before starting:

- The release of libc++: 12.0.1 (2021) was chosen for GCC 9. The build machine
  has GCC 14, so a newer one is possible, with more of C++20 and 23.

The ISO has no C++ compiler (TinyCC is for C); clang comes from the Software
Center.

## In the DevKit, after the release of 2027.1: MGF for Rust

Decided on 2 January 2027: a Rust crate, `mgf`, becomes a part of the DevKit,
so that developers can release apps with windows for LeptOS in Rust. Nothing
in LeptOS changes for it, so it waits for no version. Tried the same day: a
Rust program with a window, a label and a button, whose handler is a closure,
ran on LeptOS with functions of `mgf.h` declared by hand.

- [ ] **`leptos-cargo` links it by itself**: today a program needs
      `--allow-shlib-undefined`, since `libmgf.so` uses other libraries.
- [ ] **The raw layer**: every function, type and constant of `mgf.h`, made
      from the header by a script, so that a new devkit renews it.
- [ ] **The safe layer**: windows, widgets, menus, lists and dialogs as types,
      handlers as closures. A program without `unsafe` must not be able to
      use a widget MGF has destroyed, or MGF from a second thread; a panic
      in a handler must not pass through C.
- [ ] **For a whole app**: translations (`libintl`), the system's file dialogs,
      a pack with its licence texts.
- [ ] A template, a guide, an example, and tests on LeptOS itself.
- [ ] It keeps the rule above: an app made with it for 2027.1 runs on every
      later 2027.x. It uses only what `mgf.h` of 2027.1 has, or says what
      needs a newer one.

Rust programs are made on Linux until the compiler runs on LeptOS: the next
section.

## In the DevKit, after 2027.1a: the Rust compiler on LeptOS

Decided on 2 January 2027: `rustc` and `cargo` become a package for LeptOS, in
the Software Center, as a port in the DevKit (beside `ports/rust`, which runs on
Linux and makes programs for LeptOS, as `ports/clang-native` is beside
`ports/clang`). With it an app in Rust can be written and built on LeptOS.

The compiler is large: on Linux its own library is 149 MB and LLVM's 208. It
loads procedural macros (`serde`'s, `clap`'s) as shared libraries. Hence:

- [ ] **First 2027.1a**: panics through shared libraries need
      `dl_iterate_phdr`; `cargo` needs more than 32 open files. Without the
      first, a compiler in one piece may do; macros are to be tried then.
- [ ] **More arguments for a started program**: 64, and 4096 bytes with the
      environment, today. `cargo` gives `rustc` more than that, so LeptOS's
      limit grows, or `cargo` puts them into a file.
- [ ] **Starting large programs faster**: clang, 94 MB, takes some 4 seconds
      each time, as all of its file is read first. `cargo` starts `rustc` once
      for every crate.
- [ ] **`cargo`**: its download of crates (libcurl, TLS), git, and a lock on
      its folders (LeptOS has no `flock`).
- [ ] **LLVM** built for LeptOS as `clang-native` does, for x86 only; the
      linker is lld, from the pack itself.
- [ ] **The `libc` crate and the patched crates** of `ports/rust` in the pack,
      so that `cargo build` works without `leptos-cargo`; and the `mgf` crate.
- [ ] **Measured**: the pack's size, memory and time for a small program, and
      for one with many crates (ripgrep).

## 2027.1b and 2027.2c: USB Wi-Fi and Bluetooth

- [ ] **USB Wi-Fi adapters** (2027.1b), with WPA2/WPA3 and a list of networks in the
      Network panel.
- [ ] **USB Bluetooth adapters** (2027.2c): keyboards, mice and gamepads, then
      headphones.

Both can be tried in a virtual machine, with the adapter passed through to
it. Cards built into a computer (PCI Express) are not part of this.

To settle before starting:

- Which adapters: the chips to support first, and one of each to test with.
- Firmware: many of these chips need a file from their maker. Whether its
  licence lets LeptOS ship it decides which chips are possible.

## 2027.1c: the Drosophila Scheduler

LeptOS has no scheduler for programs: `svcd` starts daemons at boot or by hand, a daemon can repeat
something by itself (`ldaemon_every`), and the Software Center's update check
keeps a small schedule of its own. One scheduler for all, before the duplicate
search and `trashratd` (2027.2a) need it.

- [ ] **A daemon**, `drosophilad` (`/etc/daemons`): runs commands every hour,
      day, week or month, or once at a given time.
- [ ] **A run that was missed is made up** soon after the next start, once,
      as a PC is often off. A change of the clock or the time zone neither
      skips a job nor runs it twice.
- [ ] **Each user has jobs of their own**, run with that user's rights. Only
      root adds jobs of the system.
- [ ] **Only when the computer has little else to do**, for a job that asks
      for it. A job still running is not started a second time.
- [ ] **A command**, `drosophila`, to list, add, remove, pause and run jobs,
      and a page
      **Schedule** in Settings: the last run, its result and output, the next
      run.
- [ ] **Packs can bring jobs**, off until the user allows them.
- [ ] **The Software Center's update check** becomes such a job, with the
      user's choice (never, every day, every Monday) kept.

To settle before starting:

- Whether a user's jobs run only while that user is logged in, or always.

## 2027.1f: `/etc/hosts` and DNS

Today names are looked up only at one DNS server, the network's (DHCP) or the
one set in `/etc/network`. Only `localhost` is known without it. Of medium
size: most of it is in `netd`, so every program has it at once.

- [ ] **`/etc/hosts`**: lines `address name other-names`, looked at before
      DNS. The file as shipped has `localhost` and the computer's own name.
      Only root changes it, and `netd` takes a change at once.
- [ ] **Names for addresses** too: `getnameinfo` and `gethostbyaddr` look in
      the file first, then ask DNS.
- [ ] **Several DNS servers** (up to three), by hand or from DHCP, which often
      names two: the next is asked when one does not answer.
- [ ] **A search domain**, by hand or from DHCP: `printer` finds
      `printer.home.example`.
- [ ] **The Network panel**: DNS from the network or one's own servers, the
      search domain, and a page for the names in `/etc/hosts`.
- [ ] **`netcfg`**: `dns` with several addresses, `search`, and `flush` to
      forget the answers kept. A lookup command that answers as programs see
      it, with `/etc/hosts`: `nslookup` asks the DNS server only.
- [ ] **Longer answers**: DNS over TCP when an answer does not fit into one
      datagram.
- [ ] **Tests**: `/etc/hosts` before DNS, a wrong line, a server that does not
      answer, a change while it runs.

To settle before starting:

- Encrypted DNS (DNS over TLS or HTTPS), so that the network does not see
  which names are looked up. Proposed: later, it is a larger change.

## 2027.2a: RatFS 0.12

### Label and UUID

A RatFS volume has no name of its own: it mounts under its partition's
(`/mnt/part1`). ext2 and FAT volumes have a label and mount under that.

Decided on 1 January 2027: format version 0.12 (12 in the superblock), a label
of 16 bytes as on ext2, and a UUID. LeptOS 2027.1 refuses a 0.12 volume; with 0.11
its checker would write zeros over the label in a repair.

- [ ] **Label (16 bytes) and UUID (16 bytes) in the superblock**, in bytes
      that are 0 today: an older volume reads as one without them.
- [ ] **The UUID**: random, made by `mkfs.ratfs` and the installer. It tells
      two volumes with the same label apart, and a volume without a label
      mounts under it, as on ext2.
- [ ] **Setting it**: `mkfs.ratfs -L`, the Disks window when it formats, and
      a way to change the label of a volume that has files on it. The backup
      superblock gets both too.
- [ ] **Using it**: the volume mounts at `/mnt/<label>` (`automount` takes a
      label and a UUID already, `fs` gives it neither); the Disks window,
      `disks` and `fsinfo` show both.
- [ ] **The checker** keeps both, and brings them back from the backup
      superblock. `ratfs_spec.md` and `ratfs_vs_ext2.md` say so.

### Space, flags, checksums, hard links

Also decided on 1 January 2027. An inode has 4 unused bytes left: 2 for the
number of links and 2 for the checksum. So inodes stay at 64 bytes, and
volumes of version 8 to 11 are upgraded without a new format.

- [ ] **5% of the blocks kept for root, but at most 2 GB**: when users have
      filled the disk, the system can still write. `mkfs.ratfs -m` sets another
      share; `df` shows users what is free for them.
- [ ] **Three kinds of feature flags**: one a server may ignore, one that
      allows reading only, one that refuses the volume. Today every unknown
      flag refuses it.
- [ ] **Checksums** of the superblock and of each inode. A wrong one gives an
      error and never wrong data; `fsck.ratfs` reports it. On a RAID 1 they
      show which copy of an inode is the right one.
- [ ] **Hard links** (`link`, `ln`), as POSIX has them: a count in the inode,
      0 in an older volume meaning one name. Files only, not directories. The
      checker counts the names, as on ext2, and no longer takes a second name
      for damage.

### Journal, and fewer writes

- [ ] **The journal covers all metadata**, not only renames and cut files. It
      may change the format, so it comes in this version.
- [ ] **RatFS writes less often**: changed blocks stay in the cache and go
      out together after some seconds, at once for `fsync` and a shutdown.
      Today 100 bytes added to a file write two blocks of 4 KB. This needs
      the journal above, or a power cut could damage the volume.

To settle before starting:

- Whether an older volume gets a UUID when it is first mounted to write, or
  only when somebody sets one. Without a label its place would change from
  `/mnt/part1` to `/mnt/<uuid>`.

## 2027.2a: a full disk

Some systems do not start, or nobody can log in, when the disk is full. Tried
on 1 January 2027 with 2027.1 and not one free block: LeptOS starts, the
desktop comes up, and a user can delete files. But `/tmp` is on the disk, and
dialogs pass their answers through it: with a full disk a file dialog's answer
is lost, and a settings window opens with the defaults in place of the user's
values.

Decided on 1 January 2027: `/tmp` stays on the disk, where large files have
room (`init` empties it at every start). What is small and only goes from one
program to another uses shared memory instead:

- [ ] **Dialogs and settings windows without `/tmp`**: a form's values and a
      dialog's answer go through shared memory. Most of it is in one place
      (`src/user/lib/gfx.c`); the settings programs write their values files
      themselves.
- [ ] **A warning** when the disk is nearly full, with a way to the trash and
      to the duplicate files (below).
- [ ] **Settings are saved whole or not at all**: check that every program
      writes a new file and renames it, so a full disk never leaves an empty
      one.
- [ ] **A boot test** with a full disk: start, log in, change a setting, open
      a file dialog, delete a file.

With the 5% for root, the system's own files have room as well.

## 2027.2a: the trash's size and emptying

- [ ] **A maximum size**: 10% of the disk, but at most 1 GB, for each disk.
      Nothing is set aside for it: an empty trash takes no room.
- [ ] **A command that cleans up**, `trashrat`: it deletes the oldest files for good,
      until the trash is within its size, and more when less than 5% of the
      disk is free. By hand it also shows what it would delete.
- [ ] **A daemon that runs it**, `trashratd` (`/etc/daemons`), on from the
      first start: when the trash grows, when
      the disk fills, and by the scheduler (2027.1c), every day or every
      Monday. It is
      turned on and off in Settings, Daemons; the size, the schedule and the
      age are set in the same place.
- [ ] **What was just deleted stays**: nothing younger than 24 hours goes by
      itself. If that leaves too little room, a notification offers to empty
      the trash. Another says what was deleted and how much came free.
- [ ] **A file larger than the trash may hold**: Files asks whether to
      delete it for good.
- [ ] **Restore**: the trash remembers where a file was, and puts it back.

## 2027.2a: finding duplicate files

Lists files with the same contents, so that the user can delete what is not
needed. It changes nothing by itself, and works on every file system: the
format of RatFS stays as it is.

- [ ] **A command** that searches a folder: first files of the same size,
      then a checksum of those, then byte by byte before it calls two files
      the same. It shows how much space would come free.
- [ ] **A regular search, off until the user turns it on**: never (as it
      comes), every day, or every Monday: a job of the scheduler (2027.1c).
      It runs as the user, in the user's own folder, when the computer has
      little else to do, and a notification says what it found.
- [ ] **What the regular search skips** (decided on 1 January 2027): files
      under 1 MB, hidden folders, and git projects (a folder with a `.git`
      in it, and all below). The command skips the same, unless an option
      says otherwise.
- [ ] **A window with the results**: choose which copies to delete; one of
      each always stays.

Not part of this: files that share blocks on the disk. That needs a count of
users for every block, a copy before a shared block is changed, a checker
that knows both, and a journal for all metadata.

## 2027.2b: RAID 0, RAID 1 and RAID 10

Several disks or partitions used as one, by LeptOS itself (software RAID).

- [ ] **RAID 1** (mirror): the same data on each disk. It goes on when one
      disk fails, says so, and copies everything to a new disk while it is
      in use.
- [ ] **RAID 0** (stripes): the disks' space together, and faster. When one
      disk fails, all of it is lost: the Disks window has to say so before
      it makes one.
- [ ] **A RAID service** between the disk drivers and the file systems: it
      serves the set as one more block device, so RatFS and ext2 need no
      change, and it claims its disks, so nothing else writes to them. A
      set can be a member of another set: RAID 10 needs that.
- [ ] **Making and watching a set**: a command and the Disks window; its
      state, a notification when a disk fails, replacing a disk.
- [ ] **Tests** in a virtual machine with several disks: a disk taken away,
      a power cut in the middle of a write, a rebuild cut off.
- [ ] **RAID 10**, last: a RAID 0 of RAID 1 pairs, from 4 disks on, with half
      their space. Reading, writing and copying to a new disk are those of
      the two above. New are the order at the start (the mirrors first, also
      with a disk missing), making it in one step, and showing it as one
      set. Tests: a failed disk in each of two pairs (it goes on), and both
      disks of one pair (the data is lost, and it says so). Linux's own
      "raid10" layout is not part of this.

Needs the SATA driver's flush first (2027.1a): without it, the disks of a
mirror may differ after a power cut and nobody knows.

To settle before starting:

- The format on the disks: LeptOS's own, or that of Linux (`md`), so that
  Linux can read the set too.
- Whether the system's root may be on a RAID, or only data volumes at first.
  For the root, the installer, GRUB and the start of the kernel have to know
  it.
- After a power cut: which copy of a mirror counts, and how to compare only
  what was being written and not the whole disk.

RAID is no backup: a deleted file is gone from both disks.

## 2027.2d to 2027.2z: laptops

Decided on 2 January 2027: what a laptop needs, one large change for each
version. The order is by what needs what, then by how much a laptop misses it.

### 2027.2d: an ACPI interpreter

- [ ] **The interpreter** for the firmware's own programs (AML). Today LeptOS
      reads tables only, and takes one value, for switching off, out of the
      DSDT. Battery, lid, touchpad, brightness keys and sleep are all
      described in AML: the versions after this one need it.
- [ ] **Events from the firmware** (the SCI, GPEs), and the embedded
      controller, through which most laptops tell them.
- [ ] Small: the power button where it is a device in AML.

### 2027.2e: touchpads on I2C

- [ ] **The I2C controllers** of Intel's and AMD's chipsets, and the GPIO pins
      touchpads use for interrupts.
- [ ] **HID over I2C**: touchpads, and keyboards connected so. The HID parser
      of the gamepads is there.
- [ ] **Gestures**: tap to click, two fingers to scroll and for the right
      button, and ignoring the palm while typing.
- [ ] Medium: the same for PS/2 touchpads (Synaptics, Elan), which are plain
      mice today.
- [ ] Settings: speed, direction of scrolling, tapping, off while a mouse is
      there.

### 2027.2f: built-in Wi-Fi: Intel

- [ ] **Intel's Wi-Fi cards** (PCI Express), the most common in laptops, on
      the Wi-Fi part made for USB adapters in 2027.1b.
- [ ] Small: the aeroplane key and switch, for Wi-Fi and Bluetooth.
- [ ] Small: a network that wants a login page (hotels, trains): say so and
      open it.

### 2027.2g: battery, lid and brightness

- [ ] **Battery**: level, time left and charging in the tray; a warning when
      low; before it is empty, save and switch off. `SDL_GetPowerInfo` and the
      Lua module get it too.
- [ ] **Lid**: opened and closed; locks the screen until there is sleep.
- [ ] **Brightness**: the keys, and a slider in the Display panel (Intel
      graphics; others through ACPI).
- [ ] Small: headphones switch the loudspeakers off. Today every output with
      a way to the converter is on.

### 2027.2h: saving power

- [ ] **The processor slower and deeper asleep when idle**: its own frequency
      control (HWP, CPPC) and the deep idle states. Today idle is `hlt`.
- [ ] **No tick when nothing happens**: it comes 100 times a second today.
- [ ] **Devices asleep** when unused: USB, sound, network, NVMe and SATA links.
- [ ] **Heat**: temperatures, fans where the system has to set them, slowing
      down before the processor gets too hot.
- [ ] Small: saving, balanced, fast, in the tray.

### 2027.2i: sleep (S3)

- [ ] **Every driver puts its device to sleep and sets it up again.** The
      largest part. Hibernation (2027.8) needs the same.
- [ ] **The kernel** saves the processors and comes back from the firmware.
- [ ] **When**: the lid, a key, the menu, after some minutes; wake by lid, key
      and power button. The screen is locked when it wakes.

### 2027.2j: sleep on newer laptops (S0ix)

- [ ] Many laptops since about 2020 have no S3: LeptOS stays on, with all
      devices in their deepest state. It needs 2027.2h and 2027.2i, and one
      device that stays awake empties the battery.

### 2027.2k: scaling for sharp screens

- [ ] **Everything 1.25 to 2 times as large**: windows, icons, pointer and
      text, in the Display panel. Today only the text can be larger. Apps that
      do not know about it are enlarged by the display.

### 2027.2l: several screens

- [ ] **A monitor or projector beside the panel**: the same picture, or a
      larger desktop, each with its own size and scale. The Intel driver has
      to set a mode from nothing, which it does not do today.
- [ ] **Plugging in and out** while it runs; windows come back to the screen
      that is left.
- [ ] Small: a key to choose (Super+P).

### 2027.2m: disk encryption

- [ ] **A lost laptop gives nothing away**: the root and the home folders
      encrypted, a passphrase at the start, in the installer. Made and opened
      by a service between disk and file system, like RAID.
- [ ] ext2 volumes, and a second passphrase to recover.

### 2027.2n: built-in Wi-Fi: Realtek, MediaTek

- [ ] The cards of the other common makers, one family at a time.

### 2027.2o: built-in sound of newer laptops

- [ ] **Sound behind a signal processor** (Intel SOF, AMD ACP): newer laptops
      have loudspeakers and microphones there and not on HD Audio. The
      processor needs firmware.
- [ ] Small: a key that mutes the microphone, with its lamp.

### 2027.2p: webcams

- [ ] **USB video** (UVC), which built-in webcams are as well: isochronous
      transfers inwards for video.
- [ ] **Who may watch**: a program asks, and the tray shows it, as for the
      microphone.
- [ ] Small: a Camera app; SDL2's and FFmpeg's input.

### 2027.2q: USB-C docks and network over USB

- [ ] **Network over USB**: adapters (CDC, Realtek, ASIX) and a phone's
      tethering.
- [ ] **USB-C**: screens through it, charging shown, docks plugged in and out.

### 2027.2r: AMD graphics

- [ ] **AMD Radeon**: modes, brightness, several screens, sleep. Until then
      such a laptop runs on the firmware's picture, without these.

### 2027.2s: card readers and eMMC

- [ ] **SD host controllers** (SDHCI) and Realtek's card readers on PCI
      Express. Readers on USB work already.
- [ ] **eMMC**, the only disk of many cheap laptops: also for the installer
      and as the system's disk.

### 2027.2t: touchscreens and pens

- [ ] **Touch and pen** through I2C and USB: taps, scrolling, pressure in
      Paint; MGF gets touch events.
- [ ] Medium: a keyboard on the screen; the picture turns with the laptop.

### 2027.2u: Secure Boot

- [ ] LeptOS starts without switching Secure Boot off: a signed first step,
      then only kernels signed by LeptOS. Needs a signature from outside the
      project (Microsoft's, for the first step), or the user's own key in the
      firmware.

### 2027.2v: VPN (WireGuard)

- [ ] WireGuard in `netd`, with a page in the Network panel, for work in
      networks one does not trust.

### For all of them

To settle before starting:

- **A laptop to test with.** Virtual machines show only a part: VirtualBox has
  a battery, QEMU can sleep (S3), and USB devices can be passed through.
  Touchpads on I2C, built-in Wi-Fi, brightness and saving power need the real
  thing. So a first trial on a laptop without files that matter would come
  before 2027.3, from 2027.2d on. Choose one common model and finish it first.
- **Firmware**: Wi-Fi cards, sound processors and AMD's graphics need files
  from their makers. Whether the licence lets LeptOS ship them is to be
  checked for each; the public repository only says where they are.
- **The ACPI interpreter**: our own, or one of the free ones (ACPICA, uACPI).
  Proposed: one of those. Firmware has many faults that they know how to
  live with.
- Bluetooth in laptops is mostly connected as a USB device inside, so the
  driver of 2027.2c should do for it.

Not planned: fingerprint readers (few have documents), and modems for mobile
networks.

## 2027.3: real hardware

Decided on 1 January 2027 (before: between 2027.1a and 2027.2). Until then
LeptOS is for virtual machines. On a real PC people keep files they have no
copy of, and the power does fail, so the disk comes first:

- [ ] The SATA flush (2027.1a).
- [ ] The journal for all metadata, and RatFS 0.12 (2027.2a): checksums,
      space for root. The format should not change soon after people keep
      their files on it.
- [ ] Then the trials on real PCs: what may fail there is listed in
      [release-2027.1.md](release-2027.1.md), "After it", and how to try one
      in [install.md](../install.md), "Trying a real PC".

RAID 1 is good to have by then, but not needed for it.

**RatFS 1.0** (0x10000 in the superblock) is the format that stays: changes
after it are optional or backward compatible (`ratfs_spec.md`, "Version
numbers"). Decided on 1 January 2027: the 0.x that is current at 2027.3 becomes
1.0. New 0.x versions may come after it, to try what is new; they may change
in ways another LeptOS cannot read.

- [ ] Programs show the version as 0.12 and 1.0, not 12 and 65536 (`fsinfo`,
      `fs`, `fsck.ratfs`).
- [ ] From 1.0 on a server refuses only another major number, or a feature
      flag that says so; today it refuses every newer version.
- [ ] **The step to 1.0**: a volume of the 0.x that became 1.0, or an older
      one, is upgraded when it is mounted to write. A later 0.x never is: its
      format is another.
- [ ] `mkfs.ratfs`, `diskinit` and the installer make 1.x. A later 0.x only by
      an option of `mkfs.ratfs`, with a warning, and never for the system's
      root.
- [ ] What proves itself in 0.x comes into 1.x as an optional feature.

## 2027.8: hibernation and fast boot

- [ ] **A swap partition**, only to keep the memory's contents while the
      computer is off. LeptOS does not move memory to disk while it runs
      (virtual memory in that sense): not in any 2027 version.
- [ ] **Hibernation**: everything that is open is there again after the next
      start.
- [ ] **Fast boot**: a setting that can be turned on and off.

To settle before starting:

- What fast boot saves. Proposed: the system after everybody has logged out,
  so a shutdown keeps no user's programs.
- Whether it is on or off at first.
- The partition: how large, made by the installer, and what an installed
  system without one does.
- Every driver must set its device up again after the start; today they do
  it once.
- The saved memory holds passwords and keys: only root may read the
  partition, and it should be encrypted or wiped after use.
- When not to use what was saved: another kernel or a system patch since
  then, other hardware, or a disk changed meanwhile by another system.
