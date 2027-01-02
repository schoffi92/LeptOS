# LeptOS 2027.1 (Whisker): 15 January 2027

For virtual machines only: that is where it is tested, and what its notes
say. Real hardware is planned for 2027.3 ("After it", below).

What has to be right before the release. New features wait, except the
Software Center. The wider list is in [usable-system.md](usable-system.md).

## Must be done

- [x] **Kernel review**, 31 December 2026: what any program could use to
      stop the machine, read its memory or become root is fixed
      (`hardtest` has the tests). Left, and to be said in the notes: a user's
      programs may still take all the memory (they are limited to 256
      processes, not in size), and giving back very much memory at once
      still holds up the other processors for a moment.
- [x] **Software Center** finished, tested, documented and committed; reviewed
      1 January 2027, the 11 faults fixed.
- [x] **Its update check is off** until the user turns it on: never (as it
      comes), every day, or every Monday. Seen on a fresh installation, 31
      December 2026.
- [x] **A busy program held up all others** on a machine with one or two
      processors: 4 KB from the disk took 82 ms beside two of them. Woken
      tasks come first now: 0.1 ms (`smp.md`, "Run queues").
- [x] **Review of the services**, 31 December 2026: the 19 faults that
      mattered most are fixed (login screen, terminals, windows, sudo, open
      files, pack installs, daemon files, ext2, TCP), with the boot test
      `srvtest` and `make tcp-check`. Smaller ones are left for 2027.1a.
- [x] **Shell and command-line tools review**, 31 December 2026: the 45
      faults that mattered most are fixed, compared with dash and GNU's
      tools; `shtest` has cases for them. Smaller ones are left for 2027.1a.
- [x] **C library and program loader review**, 31 December 2026: 25 faults
      fixed (threads with `fork`, files several processes write, signals
      during calls, full pipes, sockets shared by threads, `bind`, shortening
      files on RatFS), compared with Debian; `p90test`, `socktest` and
      `dltest` have cases. File numbers have 64 bits now: programs built
      before must be built again. Smaller ones are left for 2027.1a.
- [x] **Desktop review**, 31 December 2026: the screen could not lock while
      the menu or a question was open; icons that did not fit were gone;
      two files with a long common beginning showed as one; a launcher of
      the user's own did not replace a shared one; `Path=` and quotes in
      launchers; a new launcher overwrote one silently.
- [x] **The root volume had 128 KB of cache**: every start of a program read
      its files from the disk again. Now up to 1/64 of the RAM, 64 MB at
      most (`cache_size` in `fs.c`): what was read before comes four times
      as fast. The first read is still 4 KB at a time.
- [x] **Simulator and devkit review**, 1 January 2027: the simulator has
      LeptOS's limits and rules again and works under Windows from folders
      with accented letters; `make devkit` leaves projects in `devkit/`
      alone; the notepad templates keep the old file when saving fails;
      `lapp-new` takes any name it allows; C++ programs can link every
      library. Smaller ones are left for 2027.1a.
- [ ] **The DevKit's ports built with the release build**: programs built
      before 1 January 2027 read files' numbers wrongly or crash. Built from
      fresh sources, installed and tried on 1 January 2027: 24 ports and
      the examples; again with the release candidate. Not built since:
      Linux, clang, Rust (ripgrep, fd, bat, hexyl), V8, Node.
- [ ] **The ports' packs on the update site**, signed with the release's pack
      key, so that Software Center offers them: above all clang, a C and C++
      compiler. Tried on 2 January: the kernel refused programs over 16 MiB
      (clang is 94; now 256 MiB at most), and the packs of clang and CMake
      from December crash, as said above. Each needs its licence texts.
      Built anew the same day and tried in LeptOS: clang builds C and C++
      programs, also with Make, Ninja and CMake; 19 others and the four
      Rust tools start, V8 and Node run a script. `make update-site` takes them from
      `release/ports/`. Linux needs nested paging, which VirtualBox does
      not pass on: it only installs there. Node and clang were installed
      by the Software Center from the finished folder (56 apps). Uploaded on
      2 January: every pack on the site is the one in the signed list, and
      clang installed from there. Left: all of them again with the release
      candidate.
- [ ] **What apps see is final with 2027.1**: every later 2027.x must run
      the apps made for it (`later-versions.md`). An incompatible change to
      a library, a call or a structure comes before the release or not in
      2027.x. Keep the release's devkit and packs for the later tests.
- [ ] **All tests on the release build**: the boot tests, the checks on the
      build machine, the simulator's and the DevKit's.
- [x] **A new user's first hour**, from the ISO, 31 December 2026, in
      VirtualBox with BIOS and EFI, in four languages. Fixed: everyone got
      the disc's accounts and passwords (the first start now asks for yours);
      a user's windows stayed open for the next person; App Manager could not
      install or remove anything; NetSurf ran without our address bar,
      keyboard layouts and copying; the desktop's menu could not be reached
      under a window; cut-off texts. Not tried: a real printer, and hearing
      the sound (the test machine has no speaker).
- [ ] The same once more on the release candidate, with the Software Center.
- [ ] **An installed system for a few days**: nothing lost after power cuts,
      no memory slowly eaten, no slowing down.
      - [x] By a test, 1 January 2027: the power cut 70 times while files
        were written, replaced and deleted on RatFS and ext2: everything
        finished before a cut was there. (Cut as VirtualBox does it: what
        reached the disk's cache counts as written.)
      - [x] 25 apps opened and closed 14 times over: the free memory stayed
        the same, and so did the speed.
      - [ ] Used by a person for a few days.
- [ ] **The update source**, <https://leptos.schoffi.hu/>.
      - [x] On the ISO as the Software Center's first source, with the build's
        keys (`patching.md`, "The update source").
      - [x] The name in DNS, and a web server with a certificate.
      - [x] Tried from LeptOS on 2 January 2027: the list, two apps installed
        (the largest among them), the window.
      - [ ] The list and packs of the release there, made with the final keys
        (`make update-site`). Its time is limited (90 days): renew it before.
      - [x] Apps that came with LeptOS are updated from it too, if the
        source's own key signed them.
      - [x] `make update-site` makes the folder to upload, with a home page.
      - [ ] On the day: `pack_release.bat`, then `make update-site`, so that the
        page offers the ISO; then upload both.
- [ ] **Signing keys**: make the final ones and back them up. After the
      release they cannot change.
- [x] **Licences**: the exception for programs, in `LICENSE`, confirmed on
      31 December 2026: apps for LeptOS may be closed source.
- [ ] **Release notes** (draft: [release-notes-2027.1.md](../release-notes-2027.1.md);
      open: the ISO's SHA-256): what LeptOS is, what it needs, how to try it, and
      what does not work: no Wi-Fi, no Bluetooth, no browser with
      JavaScript; that it is tested in virtual machines and meant for them.

- [ ] **The source on GitHub**, the ISO at
      <https://leptos.schoffi.hu/leptos-2027.1.iso>. `pack_release.bat`
      makes `release\leptos-2027.1.iso` and its `.sha256`.
      - [x] No bought or downloaded artwork in the repository or the ISO:
        the Retro theme's icons are drawn by `tools/retroicons` now;
        `docs/design` and `docs/leptGP` stay out of git.
      - [x] Doom without `doom1.wad`: it says where to put one.
      - [x] The address of GRUB's source: in the image's licences,
        licenses.md and the release notes. It must also stand beside the
        ISO on the site.
      - [ ] **Published without the history**, because old commits have the
        bought pictures and a private email address. Not a push of this
        repository: `git archive` of the released commit, unpacked into a new
        folder, and a first commit there with the name and address its
        author wants to show. Tag it `2027.1`.

## Should be done

- [x] The DevKit's C ports (16), examples (7) and templates (9) built on
      LeptOS itself, installed and tried, 31 December 2026.
- [x] `sudo leptinstall`, as install.md writes it, found nothing: `sudo`
      looks in `/sbin` now, and `sudo ./name` runs the one in this folder.
- [ ] Hungarian, German and French texts read by someone who speaks them.
- [x] The file dialog went behind its program's window when that was clicked.
- [x] A file dialog opened by a program that names no folder started in `/`,
      where a user may not save. It starts in the user's folder now, and its
      name field takes a path as well.
- [x] Files and the file dialog showed the dot folders (`.config`, ...) to
      everyone. Ctrl+H shows them now.
- [x] The desktop, Files and lists sorted accented names last: "Óra" came
      after "Zenegép".
- [x] The simulator's Jukebox check failed once while other tests kept the
      build machine busy: it gave the sound a fixed 0.3 seconds. It waits for
      what it checks now.
- [x] `sdltest` failed now and then on a busy machine ("a second of it,
      sample by sample"): the first 5 ms of a recording could lack the right
      channel, which is linked after the left one. SDL and `record` leave
      that block out.
- [x] Sound under overload: a node's sound came to lose two blocks of every
      six, and went on so for every later program. When interrupts come
      late, the HD Audio and AC'97 drivers change to buffers of 1536 frames
      for good; `audiod` kept half the ring ready at most, too little for
      those, and stopped waiting for the nodes. It keeps two such buffers
      now (70 ms instead of 43, only then).
- [x] Commands wrote each line by itself, also into files and pipes
      (`seq 60000 | sort` took 7 seconds). In blocks now, as everywhere:
      programs that start another and read its output as it comes need it
      to `fflush`.
- [x] The display server kept 4 to 8 KB for every window there had been,
      and any program for the memory it mapped and gave back: the page
      tables. They are freed now.
- [x] Ctrl with a letter wrote the letter into the password fields of the
      login and lock screens, unseen.
- [x] The source builds from an export without history, in an empty folder:
      1 January 2027. A scan of it found no personal data and no keys but
      the tests' own.

## Dates

Agreed on 31 December 2026.

| Until | |
|---|---|
| 5 January | kernel fixes and the Software Center are in |
| 10 January | no more changes but fixes; first release candidate |
| 14 January | last candidate, all tests, keys backed up |
| 15 January | release |

## After it: real hardware, 2027.3

What has to be ready before is in [later-versions.md](later-versions.md).
Tested on real PCs ([install.md](../install.md), "Trying a real PC"). The
kernel review of 31 December 2026 read the source for what may fail there;
none of it has been seen on a machine:

- [ ] SATA: the controller's registers may not start at a page's start
      (`grant_pages`): no disk then. A disk not yet spinning when the kernel
      looks is left out (`start_ahci`).
- [ ] Sound: subclass 01 of newer laptops is taken for AC'97. (Up to four HD
      Audio controllers are used since 31 December 2026.)
- [ ] Start: control register bits the firmware left on (5-level paging,
      SMAP) are kept (`start.asm`).
- [ ] Devices without an address from the firmware, or asleep (D3), are
      started all the same (NVMe, xHCI, network).
- [ ] ACPI: `X_DSDT`, a table with a wrong checksum, more than 64 tables.
- [ ] Restart with VT-x on may hang (`power_reboot`).
- [ ] Interrupts for processors with an APIC id over 255.
- [ ] Random numbers: a processor whose RDRAND always says the same.
