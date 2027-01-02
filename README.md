# LeptOS

LeptOS is a Unix-like operating system for x86-64, written from scratch, with a microkernel-style design and a POSIX layer for porting software. The kernel handles only what must run in privileged mode. Drivers, filesystems, daemons, and applications run in user space.

It is not certified as UNIX, and the POSIX layer does not cover the whole standard: `docs/posix.md` says what is there and what is missing.

## Licence

LeptOS is free software under the GNU General Public License, version 2 or
later, with an exception: programs written for LeptOS may have any licence
(`LICENSE`). Other people's work in it has its own (`docs/licenses.md`; on
the image, `/usr/share/licenses`).

## Toolchain

- Built on Linux (Debian, Ubuntu): `install_deps.sh` installs all the build needs, `python3 third_party/fetch.py` gets the third-party sources, `make iso` builds `build/ratkernel.iso`. On Windows, `install_deps.bat` and `pack_release.bat` do it on a Linux machine reached with ssh, such as a virtual machine with this folder shared, or in WSL (`tools/on_build_machine.bat` says how to choose)
- NASM for boot code, C for everything else
- GNU gettext on the build machine (`msgfmt`, `xgettext`) for the translations
- Multiboot2 boot via GRUB
- The virtual drive is a Multiboot module loaded by GRUB

## Architecture

### Kernel

- Boot (long mode setup, Multiboot2 info parsing)
- Interrupt handling (IDT, the PIC, the local APIC, MSI and MSI-X for PCI devices; `docs/interrupts.md`); drivers as programs outside the kernel, and how to write one (`docs/driver_development.md`); the clock from the HPET or ACPI PM timer, the tick from the local APIC timer; a relocatable kernel using all the RAM; a panic screen and a crash record that survives a restart (`docs/boot.md`); every processor core started at boot and running user threads, under a big kernel lock (`ncpus=`, `/proc/cpuinfo`; `docs/smp.md`)
- ACPI tables from the boot loader (UEFI) or the BIOS area; restart through the ACPI reset register
- Memory management (physical memory, paging, heap)
- Scheduler, system calls, IPC; threads, with each thread's x87, SSE and AVX registers saved at every switch (XSAVE where the CPU has it; `docs/threads.md`)
- ELF loader and user mode; dynamically linked programs (it maps the dynamic loader `ld.so` beside them) and `mprotect` with W^X
- Driver framework: port I/O, IRQ forwarding, DMA, driver loading from GRUB modules
- Kernel console for boot messages and panics
- Kernel log ring buffer, forwarded to the log service
- Virtual machines: what a program needs to run another system as a guest (AMD SVM or Intel VT-x with nested paging; members of the group `virt`; `docs/virtual-machines.md`)

The kernel contains no ATA, SATA, or other storage drivers, and no filesystem code.

### User-space drivers and services

- Block driver for the GRUB virtual drive
- Disk drivers: `ahcid` (SATA) and `nvmed` (NVMe); the system's disk is the one `root=` names (`docs/install.md`)
- Writable filesystem driver
- Removable storage: USB sticks, disks and card readers, mounted when plugged in and ejected safely (`docs/usb.md`); FAT and exFAT through ChaN's FatFs (`docs/fat.md`); CD/DVD drives on SATA and USB with ISO 9660 (Rock Ridge, Joliet), `mkiso` for images and `burn` to write them (`docs/cdrom.md`)
- Filesystem checkers `fsck.ratfs` and `fsck.ext2`: e2fsck's passes, options and exit codes; at boot they check a volume that was not left clean before its server starts, and the build checks every image it makes (`docs/fsck.md`)
- Log file service
- Keyboard and mouse: PS/2, and USB through the xHCI driver `xhcid` (keyboards, mice, hubs, storage, sound cards, MIDI devices, plugging in and out; `docs/usb.md`), all feeding the input service `inputd`, which also repeats held keys; mouse wheels (PS/2 IntelliMouse and USB) scroll the window under the pointer (`docs/input.md`)
- Game pads and joysticks on USB: Xbox One/Series and Xbox 360 controllers, DualShock 4 and DualSense, and any HID pad, read by `xhcid` into `inputd`'s pad service in one standard layout, with rumble; each user's dead zones, calibration and button layout applied there (Settings > Game Controllers; `docs/gamepads.md`)
- Games: time played, achievements with toasts as they unlock, the Games app, a full-screen couch view for a pad, and Super+G over a running game (`docs/games.md`)
- Serial driver
- Installer: `leptinstall` and the Install LeptOS window put GRUB and a boot partition on a disk, so it starts LeptOS without the ISO, with UEFI or a BIOS (a GPT disk; `docs/install.md`); you tick which of the bundled apps get installed
- Network card drivers: `e1000d` (Intel PRO/1000, 82574, and the I217/I218/I219 in Intel's chipsets) and `rtl8168d` (Realtek RTL8111/8168, RTL8101/8102); the kernel starts the first card it has a driver for (`docs/networking.md`)
- A firewall in the network service: stateful, on from the first boot (nothing new comes in unless a rule allows it), rules per app, program or user, flood and scan protection, rules in `/etc/firewall.conf` (`docs/firewall.md`)
- Display drivers in the display server: the boot framebuffer (kernel console hands over on startup) VMware SVGA II (VirtualBox VMSVGA) with screen modes and a hardware cursor, and Intel integrated graphics (Haswell to Raptor Lake without Ice Lake: HD 5000 and 6000, HD 500s and 600s, UHD, Iris Xe; untried on real hardware); in VirtualBox the screen follows the VM window and the mouse is integrated (`docs/display.md`)
- PC speaker driver
- Window manager and drawing protocol
- init: starts the programs listed in `/kernel/launch.list` after boot, each as the user the list names (the list must be changeable by root only)
- Pseudo-terminal service (line editing, echo, raw mode; programs read and write their terminal through stdin and stdout), which also carries pipes between processes
- Playback service `audiod` (phase 5): mixes the streams of several programs and feeds whichever sound driver is running (a USB card or headset takes over while it is plugged in)
- Registry service `regd`: the installed app packs (`.lapp`)

### POSIX layer

Newlib with system call stubs, providing only what the planned applications use:

- Memory: `malloc`, `free`, `realloc`, anonymous `mmap`, `munmap`
- Stdio and files: `open`, `read`, `write`, `close`, `lseek`, `fstat`, `dup2`
- Processes: `posix_spawn`, `waitpid`, `exit`, `getenv`, `chdir`, `getcwd`; `pipe` (within a program, or between processes: an end passed to a child moves the pipe to the pseudo-terminal service), `FD_CLOEXEC`, scripts with `#!` (the interpreter is started), `waitpid` for any child and with `WNOHANG`
- Text: `regcomp`/`regexec`, `fnmatch`, `glob` (from newlib's `libc/posix`)
- Users and permissions: `getuid`, `setuid`, `chmod`, `chown`, `umask`, `access`, `getpwuid`, `getgrgid` (owner, group and `rwx` bits on RatFS files, checked by the filesystem server; users and groups named in `/etc/passwd` and `/etc/group`)
- Terminal: `openpty`, `isatty`, `tcgetattr`, `tcsetattr`, `cfmakeraw`, `tcgetwinsize` (raw mode and echo)
- Time: `clock_gettime`, `nanosleep`
- Shared libraries: newlib and the POSIX layer are `/lib/libc.so`, the graphics library `/lib/libgfx.so`, Mbed TLS with our TLS and HTTP layers `/lib/libtls.so`, and `libcurl.so`, `libz.so`, `libpng.so`, `libjpeg.so`, `libcjson.so`, `liblua.so` (any app can run Lua code), `libfreetype.so` (fonts), `libogg.so` and `libvorbis.so` (with `libvorbisfile.so` and `libvorbisenc.so`: Ogg Vorbis audio), `libaudiodec.so` (sound files: WAV, MP3, FLAC, Ogg Vorbis), `libwebp.so` (with `libwebpdemux.so`, `libwebpmux.so`, `libsharpyuv.so`: WebP images, also in NetSurf), `libimage.so` (one call for PNG, JPEG, GIF, BMP, TGA, PNM and WebP; Lua's `gfx.loadimage`; it writes PNG too), `libtcc.so` (TinyCC), `libffi.so` (calls and closures described at run time; see `docs/libffi.md`), `libmonocypher.so` (Ed25519, X25519, BLAKE2b, ChaCha20-Poly1305: the signing tools' cryptography, `docs/signing.md`), `libSDL2.so` (`docs/sdl2.md`), `libintl.so` (translations), `libGL.so` and `libGLU.so` (OpenGL 1.1 in software, `docs/opengl.md`), `libmgf.so` (widgets, `docs/mgf.md`), `libgame.so`, `libdaemon.so` and `libsound.so` (software sound cards and effects, `docs/sound.md`), `libexpat.so` (XML), the office programs' `liblept2d.so`, `libtextlayout.so`, `libpdfout.so`, `liboffice.so`, `libsheet.so`, `libmail.so`, `libpim.so` and `libprint.so`, FFmpeg's `libavcodec.so`, `libavformat.so`, `libavutil.so`, `libavfilter.so`, `libavdevice.so`, `libswscale.so`, `libswresample.so` and `libdav1d.so` (AV1; `docs/video.md`); programs can load libraries while running (`dlopen`); every POSIX app is dynamically linked against them. Versioned as on Linux: `libz.so.1.4.0`, with links `libz.so.1` (the soname programs load) and `libz.so`. A pack may carry libraries of its own (`lib/`, found through `$ORIGIN` only inside the pack) or install shared ones into `/lib` as a library pack, which `pkg` keeps apart from the system's and checks against each app's `needs`. See `docs/shared_libraries.md`

Also there since the networking phase: sockets, and `poll`/`select` over sockets and the terminal. Since then: threads (`pthread`, thread-locals, futexes; `docs/threads.md`) and, since the signals phase, POSIX signals between processes: `kill`, `sigaction`, blocking, `sigwait`, process groups and sessions, job control on terminals (Ctrl+C, Ctrl+Z, `fg`/`bg` in the shell) and per-thread signals (`docs/signals.md`). Pipes between processes (through the pty service) since the shell phase, and `popen`, `pclose` and `system` (`/bin/sh -c`) since libc 2.4. Since the POSIX.1-1990 phase, every interface of IEEE 1003.1-1990: `fork` (copy-on-write) and the `exec` family, open file descriptions shared after `fork`, `fcntl` record locks (`lockd`), FIFOs (`mkfifo`), real, effective and saved IDs with set-user-ID programs on the root volume (`setidd`), and `cpio`; the boot test `p90test` checks them (`docs/posix.md`). Not included: writable shared file `mmap`.

## Applications and Libraries

- Lua 5.5 interpreter (`/bin/lua`): an interactive prompt in the terminal, and scripts with arguments (`lua /hello.lua Ada`); `require` looks in `/lib/lua` and the working directory
- cJSON (JSON parsing)
- Shell (`/bin/sh`): most of the POSIX shell language: quoting, variables and `${...}` forms, `~`, globbing, pipelines, `;` `&&` `||` `!`, background jobs (`&`, `jobs`, `wait`), redirections and here-documents, `if`/`while`/`until`/`for`/`case`, functions, `$(...)`, `$((...))`, `sh -c`, `sh file` and `#!` scripts; built-ins from `cd` to `test`, `read` and `getopts` (`help` lists them). At the prompt: line editing, history (Up/Down, `~/.sh_history`), Tab completion, Ctrl-C to drop a line, a `PS1` with `\u \h \w \W \$`. Programs are found in `$PATH` (else `/bin`), then as a pack's command
- Text tools in `/bin`: `grep` (basic, extended and fixed patterns, `-r`), `sed` (addresses and ranges, `s///`, hold space, branches, `-i`), `sort` (keys, numbers), `uniq`, `wc`, `head`, `tail` (`-f`), `cut`, `tr`, `tee`, `xargs`, `nl`, `seq`, `printf`; checked against GNU's on the build machine
- File and system tools in `/bin`: `find` (tests, `-exec`, `-delete`, `-prune`), `diff` (normal and unified, `-r`, `-N`), `less` (search, keys), `tar` (ustar with GNU long names, `z`), `gzip`/`gunzip`/`zcat`, `zip`/`unzip`, `ps`, `df`, `du`, `date` (formats, `-d @N`), `uname`, `env`, `whoami`, `which`, `stat`, `cmp`, `sleep`, `basename`, `dirname`, `true`, `false`, `clear`; `ls` sorts, shows columns and takes `-laRhSt`; getopt takes a lone `-` as standard input; `chmod` takes symbolic modes (`+x`, `go-w`) and `-R`. The shell's language: `docs/shell.md`; every command's options: `docs/commands.md`, and all of them by what they are for: `docs/commandline.md`
- Terminal window (80x25, can be maximised: programs see the new size; ANSI escapes and colours, 200 lines of scrollback with Shift+PgUp); runs the shell (`termdemo` remains as a standalone demo)
- The desktop: icons, its right-click menu, and the keys that work everywhere (Alt+Tab, Super+D/E/L/Up/Down, PrtSc). See `docs/desktop.md`
- Lua terminal editor: the Text Editor (selection, clipboard, undo/redo, find and replace, go to line, line numbers, colours for Lua, C, shell, Markdown and JSON; `docs/edit.md`)
- System monitor: terminal version (`sysmon`) and a window (`monitor`): CPU history, memory, sound level, processes with their CPU share, "End process"
- A C compiler on LeptOS: `/bin/tcc` (TinyCC) makes LeptOS programs, or compiles and runs at once (`tcc -run -lgfx window.c`); headers in `/usr/include`. `leptos-cc` takes the DevKit driver's options on LeptOS itself, with `ar` and `pkg-config` beside it. See `docs/tinycc.md`
- Writing apps: `make devkit` makes a developer kit (headers, libraries, `leptos-cc` for host gcc, `mkpack`, templates for Lua and C apps, the documents in Markdown and HTML; `docs/devkit.md`; the DevKit app and the `devkit` command build and install the DevKit's ports on LeptOS itself: `docs/devkit-ports.md`); the app pack format (`docs/manifest.md`), the Lua modules `term`, `gfx`, `zip`, `sys`, `audio`, `mgf`, `game`, `app`, `test`, `daemon` and Lua C modules (`docs/lua_api.md`; `lua --test` runs a pack's unit tests, `lua -m` shows what a module offers), the C libraries for windows, images and sound (`docs/gfx_api.md`), and MGF, LeptOS's widget toolkit (`docs/mgf.md`), and drawing pages: vector graphics and paragraphs (`docs/lept2d.md`)
- Daemons: the daemon manager `svcd` starts the system's daemons from `/etc/daemons` at boot, restarts them, and stops, pauses and resumes them (`daemon`, Settings > Daemons); daemons in C on `/lib/libdaemon.so` or in Lua with `require "daemon"`, shipped as `native-daemon` and `lua-daemon` packs that `pkg install` sets up. See `docs/daemons.md`
- Signing files: `/bin/minisign`, compatible with minisign elsewhere (Ed25519 keys; a password-protected secret key; signatures with a signed trusted comment). See `docs/signing.md`
- Signed packages: the build signs every `.lapp` (a minisign signature of its `SHA256SUMS`); `pkg install` takes only packs signed by a key in `/etc/pkg/keys` (`pkg verify`, `pkg keys`, `--allow-untrusted`). See `docs/signing.md`
- Encrypting files: `/bin/age` and `/bin/age-keygen`, compatible with age and rage (X25519 keys, passphrases, armor; not age 1.4's post-quantum keys). See `docs/signing.md`
- SSH keys and signed git commits: `/bin/ssh-keygen` (Ed25519 keys, `-Y sign`/`verify`, OpenSSH's files and messages); `git commit -S`, `git tag -s`, `commit.gpgsign`, `git verify-commit`, `git log --show-signature`, byte for byte what git with OpenSSH makes ("Verified" on GitHub). See `docs/git.md`
- Sound: `play` (WAV, MP3, FLAC, Ogg Vorbis, through `libaudiodec.so`), `record` (the microphone, what is heard, or one program's sound, to a WAV file), a Lua `audio` module, Doom sound effects and music (a SoundFont synthesizer)
- Software Center (the pack `software`, and the command `scpt`): installs and updates apps and LeptOS itself from signed sources: LeptOS's own (<https://leptos.schoffi.hu/>) and any the user adds; if the user wants, it looks every day or every Monday, and says what is newer. Its source code is in the DevKit (`src/packs/software/pack.mk`)
- SDL 2 (`libSDL2.so`): games and media programs written for SDL build unchanged; windows, the software renderer, OpenGL, sound, threads, events, joysticks and game controllers, relative mouse mode for mouse look. See `docs/sdl2.md`
- OpenGL 1.1, our own, drawn in software (`libGL.so`, `libGLU.so`), on every processor core (the picture's rows shared out among threads): through SDL or on a gfx window (`<GL/lept.h>`); post-processing on the finished picture (FXAA, bloom, depth of field, fog, colour grading, CRT scanlines, ...; `LEPTOS_GL_POST` for any program); the Gears demo. See `docs/opengl.md`
- Video and audio files: FFmpeg 9.1 (`/bin/ffmpeg`, `/bin/ffprobe`) with dav1d for AV1, and the Video Player (FFmpeg's `ffplay`): H.264, HEVC, AV1, VP8/VP9, MPEG-4, WMV, Theora and more, in MKV, MP4, WebM, AVI, MPEG-TS and others. See `docs/video.md`
- Tray at the right of the top strip: clock, and volume with a popup slider and mute
- Screen lock: Super+L or the desktop menu, or after the idle minutes set in the Display settings; the password brings the session back. See `docs/screen_lock.md`
- Volume mixer (`volumemixerdlg`, from the tray's Mixer... button): a volume for each app, saved per user with the master volume. See `docs/sound.md`
- Sound Links (`patchbay`): the audio graph as boxes and cables to connect with the mouse; links made there come back with their programs. See `docs/sound.md`
- Display settings: the screen resolution, per user, with a 15-second "Keep this resolution?" (`displayset`, `~/.config/display`; `/etc/display` for the login screen). See `docs/display.md`
- The user's language: chosen in Appearance from /usr/share/system/lang, set as LANG at login, read by programs with `sys.lang()` (Lua) or `user_lang()` (C). See `docs/language.md`
- Localization: the desktop, the system's windows, the apps and the browsers in English, German, French or Hungarian; `/lib/libintl.so` (gettext-compatible, GNU `.po`/`.mo` catalogs, `sys.gettext` in Lua) and numbers, sizes and dates in the language's way. Building needs GNU gettext. See `docs/localization.md`
- Paint app (BMP save and load)
- Run as root: a sudo service and a password prompt drawn by the display server (members of `wheel`, own password, asked every time), used both by the "Run as root" window and by `sudo` in the terminal (the root program shares the terminal, handed over by a suspend / pty-grant / resume handshake)

- Jukebox: a music player in Lua (a `.lapp`): MP3, FLAC, Ogg Vorbis and WAV, a player window with a spectrum or level meter, seek bar, shuffle and repeat, a 10-band equalizer with presets, and a playlist window with M3U files; internet radio (MP3 and Ogg Vorbis stations over http and https, built-in and your own, with the song playing); it opens sound files from Files and remembers the list. See `docs/jukebox.md`
- Image Viewer: a Lua app (a `.lapp`) for PNG, JPEG, GIF, BMP, TGA, PNM and WebP up to 50 megapixels: fitted to the window and smoothly scaled, zoom with the wheel at the pointer, drag to move, the folder's other pictures with the arrows, turn and mirror, a slideshow, Delete to the Trash. Files opens pictures with it. See `docs/imageview.md`
- Documents: a viewer for Word (DOCX) and OpenDocument (ODT) files, in C on MGF: pages as they will be printed, with the letter widths of Arial, Times New Roman, Courier New, Calibri and Cambria, headings to jump to, find, copy, export to PDF. See `docs/office.md`
- Spreadsheet: a program (a `.lapp`) for XLSX, ODS and CSV files, in C on MGF: 223 functions, formulas by pointing, fill, sorting, filters, charts, several sheets, undo, page setup and PDF. See `docs/spreadsheet.md`
- Mail: a program (a `.lapp`) for electronic mail over IMAP and SMTP, in C on MGF: folders, conversations, HTML messages, attachments, search, drafts, notifications; pictures on the net only when asked for. See `docs/mail.md`
- Calendar and Contacts: two programs (`.lapp`s), in C on MGF: a month, a week, a day or a list, events that repeat, reminders as notifications, address books; accounts on CalDAV and CardDAV servers; `.ics` and `.vcf` files; Mail offers the contacts' addresses. See `docs/pim.md`
- Printing: network printers that speak IPP (IPP Everywhere, AirPrint), found on the network or typed in; Print in Documents, Spreadsheet and Editor, `lp` in the shell, a PDF file instead of paper; Settings > Printers; `libprint.so` for programs. See `docs/printing.md`
- Electronic mail for programs (`libmail.so`, ours): messages read and written (MIME, old character sets), IMAP and SMTP over TLS, a copy of the folders on the disk. See `docs/mail.md`
- Screenshots: PrtSc saves the screen to `~/Pictures`, Alt+PrtSc the active window, Shift+PrtSc asks where; `screenshot` in the shell, `gfx.screenshot` in Lua. See `docs/screenshots.md`
- The clipboard: text to 4 KB, several files at once in Files, pictures (Image Viewer, Paint, Ctrl+PrtSc) and sounds; copy and paste in the Terminal; `clip` in the shell; C and Lua. See `docs/clipboard.md`
- Archives: a Lua app (a `.lapp`) for zip, tar, tar.gz and gz files: their folders, unpack all or the selection, open a file from inside, pack a folder into a new zip or tar.gz. Files opens archives with it. It drives `unzip`, `zip`, `tar` and `gzip` through `io.popen`. See `docs/archives.md`
- LeptOS GP: a pseudo-3D 1960s grand prix time trial in Lua (a `.lapp`): an oval, a figure eight and generated tracks, checkpoints and track limits, road hazards, score tables, a ghost of your best run, engine sound and menu music. See `docs/leptgp.md`

Phases 1 to 7 are complete, and so are the later ones below.

## Development Phases

Estimates assume about 15 hours a week of part-time work, starting 4 January 2027. Total: 94–122 weeks (about 22–28 months).

### Phase 1

| Sub-phase | Weeks | Ends (approx.) | Done when |
|---|---|---|---|
| 1. Basic kernel | 21–24 | Late May–June 2027 | Kernel boots, logs to a file on the drive, runs user programs |
| 2. Desktop | 16–19 | Mid-September–early November 2027 | Windows draw and receive keyboard and mouse input |
| 3. Apps | 18–19 | Late January–mid-March 2028 | Planned console applications run |

### Phase 2: Storage

Files survive a reboot: a SATA driver replaces the drive in RAM. The target is the AHCI (SATA) controller of a VirtualBox VM. (NVMe SSDs and installing to a real disk came later; see Installing.) A blank disk is laid out once: a GPT with the partitions for starting from it, the RatFS root in partition 1 (10% of the disk, at least 1 GiB, or what `rootsize=` on the kernel command line says) and an ext2 data volume in the rest (`/mnt/data`). RatFS volumes can be up to 16 TiB and files up to 4 TiB (`docs/ratfs_spec.md`). A disk that is not blank and not LeptOS's own is left alone, so attaching the wrong virtual disk cannot destroy it.

| Item | Weeks |
|---|---|
| PCI enumeration, and giving one PCI device to one driver | 1–2 |
| Kernel: map a device's registers (MMIO) and DMA memory (with its physical addresses) into its driver | 2–3 |
| AHCI driver: start the ports, IDENTIFY, READ/WRITE DMA EXT, FLUSH CACHE; it serves the block protocol `blockd` serves, so the filesystem does not change | 3–4 |
| Root filesystem on the SATA disk instead of the GRUB module; a disk image for the VM | 1–2 |
| RatFS durability: a backup superblock, and no data lost when a write is interrupted (`docs/ratfs_journal.md`) | 2–3 |

Done when files written in LeptOS are still there after the VM restarts. Phase 2 totals 9–14 weeks, about 2–3.5 months.

The AHCI driver reads and writes memory directly (DMA), and nothing stops a device from writing anywhere in memory (no IOMMU), so it is trusted like the kernel: the kernel starts it as root and gives it only the SATA controller.

### Phase 3: Mounts and VFS

Several filesystems in one tree. A mount table in the POSIX layer routes each path to the server that owns it (the longest mount point that is a prefix of the path wins); a root-only `mountd` holds the authoritative table and decides who may mount. Each filesystem server still owns its own subtree, and there is no central server on the read/write path. Scoped to VirtualBox. One foreign filesystem: ext2, served by our own `ext2fs` and formatted by our own `mkfs.ext2`, as a data volume other systems can read too (`docs/ext2.md`). Nothing FUSE-like. (FAT and ISO 9660 came later, for removable storage: `docs/fat.md`, `docs/cdrom.md`.)

| Item | Weeks |
|---|---|
| MBR (and optionally GPT) partition-table reader, so one disk can hold several filesystems | 1 |
| Mount mechanism: `mountd` (root-only mount/umount, the authoritative table), the POSIX longest-prefix routing, and crossing `..` back out of a mount point | 3–5 |
| `devfs` at `/dev`: pty, null, zero, full and serial as files | 1–2 |
| `procfs` at `/proc`: the process list and kernel statistics (needs a statistics system call, which the system monitor wants too) | 2–3 |
| `mount` and `umount` tools, and `/etc/fstab` auto-mounted by `init` at boot | 1 |

Done when a second RatFS partition mounts at `/mnt` and survives a reboot, and `/dev` and `/proc` appear in the tree. Phase 3 totals 8–12 weeks, about 2–3 months.

### Phase 4: App Registry and Packages (done)

| Item | Status |
|---|---|
| `.lapp` app packs (zip, a JSON manifest, `mkpack`), mounted read-only by `packfs` | Done |
| Registry service `regd`, the `pkg` installer (SHA-256 check, signed packs) and the registry editor | Done |
| Launcher and desktop integration (`applaunch`, crash logs), the Application Manager | Done |
| `lua-app` packs on the shared `/bin/lua` (Lua and module version checks) | Done |
| GUI text editors (`mdedit`, `edit.lapp`) and the GUI terminal | Done |
| Later: per-user installs, the desktop finding installed packs by itself | Deferred |

### Phase 5: Sound and GUI apps

Sound on all three audio controllers a VirtualBox VM can have: ICH AC'97, Intel HD Audio and Sound Blaster 16. A VM has one of them at a time. The kernel finds which one is present and starts the matching driver. Every driver serves the same PCM protocol to the playback service `audiod`, so programs never know which card is underneath. `audiod` has its own mixer and resampler; sound files are decoded by `libaudiodec.so`.

| Item | Weeks |
|---|---|
| Kernel: find PCI devices by class and decode their BARs (I/O ports or MMIO); DMA memory the ISA DMA controller can reach (below 16 MB, not crossing 64 KB) | 1–2 |
| `audiod` and the audio protocol: per-program streams, mixer, resampler, master volume; a null driver for testing | 2–3 |
| AC'97 driver (the mixer and bus-master registers, a buffer-descriptor list) | 2–3 |
| Intel HD Audio driver (the CORB/RIRB command rings, walking the codec graph from DAC to output pin, stream descriptors) | 4–6 |
| Sound Blaster 16 driver (DSP reset and probe, 8237 ISA DMA in auto-init mode, 16-bit stereo) | 2–4 |
| Programs that play sound: a `play` tool (WAV), a Lua `audio` module, Doom sound effects; WAV/MP3/FLAC decoding | 2–4 |
| Desktop tray (clock, volume) | 2–3 |
| GUI system monitor | 1–2 |
| Pseudo-3D carriage ride game | 3–4 |

Done when Doom plays its sound effects on each of the three controllers. Phase 5 totals 19–31 weeks, about 4.5–7 months.

### Phase 6: Networking

The VirtualBox network card (Intel PRO/1000, "e1000") behind VirtualBox's NAT. A user-space driver moves frames in and out, and a network service `netd` runs the protocol stack. Programs reach it through sockets in the POSIX layer. This also lets files come in from outside (until now they arrive only through the build or a mounted disk).

| Item | Weeks |
|---|---|
| e1000 driver: the receive and transmit descriptor rings, the MAC address, interrupts | 2–3 |
| `netd`: Ethernet, ARP, IPv4, ICMP (`ping`) | 2–3 |
| UDP, a DHCP client, a DNS resolver | 2–3 |
| TCP (connect, listen, retransmission, closing) | 4–6 |
| Sockets in the POSIX layer (`socket`, `bind`, `connect`, `send`, `recv`, `getaddrinfo`) | 2–3 |
| Tools: `ifconfig`, `ping`, `nslookup`, and an HTTP download tool that saves a file to the user's home directory | 1–2 |

Done when LeptOS gets its address by DHCP, pings a host by name, and downloads a file over HTTP. Phase 6 totals 13–20 weeks, about 3–5 months. The protocol stack is our own (`docs/networking.md`).

### Phase 7: GPU

| Item | Weeks |
|---|---|
| A display-driver interface in the display server; the kernel hands over the graphics card | done |
| VMware SVGA II driver (VirtualBox VMSVGA): command FIFO, screen modes, hardware cursor | done |
| Screen modes at run time, and the Display settings (per user) | done |
| Intel integrated graphics, display 7 to 10 and 12/13 (Haswell to Raptor Lake, not Ice Lake): the firmware's pipe and plane, EDID over AUX and GMBUS, modes through the pipe scaler, the cursor plane; written without the hardware (`make intel-check`), untried on a real machine | done |
| VirtualBox's guest device (VMMDev, `vmmdevd`): the screen follows the VM window, mouse integration | done |

The desktop runs on VMSVGA in VirtualBox at any of its modes, follows the VM window's size, and takes the host's mouse without capture (`docs/display.md`). The Intel backend waits for its first real machine (the checklist is in `docs/display.md`).

Not in the plan: display-only support for one AMD card (3–6 months), and 3D acceleration, which needs a Unix compatibility layer and would take years.

### Installing (done)

A disk that starts LeptOS by itself, and what a PC needs to run it: BIOS boot at first; UEFI came with Real PCs, below. The installer copies the running system, so what is installed is what was booted (`docs/install.md`).

| Item | Status |
|---|---|
| Boot modules readable (`/proc/boot`), `root=` picks the system's disk by its MBR signature, `root=ram` runs from memory | done |
| Disk layout 2: a boot partition (ext2 `LEPTBOOT`), GRUB in the MBR and before the first partition; `make disk` builds an installed disk image | done |
| The installer: `leptinstall` (list, install, erase, update) and the Install LeptOS window | done |
| A slim system: the packs are boot modules, not on the RAM drive (64 MiB); the installer ticks which apps go on the disk, and an installed disk keeps neither the drive nor the packs in memory | done |
| NVMe driver `nvmed` | done |
| One input service, `inputd`, for every keyboard and mouse; key repeat there | done |
| USB: the xHCI driver, keyboards and mice (HID boot protocol), hubs, plugging in and out (`docs/usb.md`) | done |

Tried in VirtualBox and QEMU; not yet on a real PC.

### Real PCs (done)

What a PC made today needs: it boots with UEFI (often without a CSM), gives PCI devices interrupts the old PIC cannot deliver, and has Intel's or Realtek's Ethernet built in. The decisions: GPT for both firmware types, the local APIC with MSI, both network families, and Secure Boot documented as "turn it off" (`docs/install.md`, `docs/interrupts.md`, `docs/networking.md`).

| Item | Status |
|---|---|
| The ISO on UEFI PCs: ACPI from GRUB's boot information, the ACPI reset register, no hang without a PS/2 controller, `make run-efi` | done |
| The local APIC, MSI and MSI-X; a driver that gets no interrupt polls its device | done |
| Libraries: MBR and GPT partition tables (`lib/parttable`, with the backup GPT), FAT32 volumes (`lib/fat32`); `diskpart`, `fs` and `fsck.ratfs` read GPT | done |
| Disk layout 3: GPT with a BIOS boot partition and an EFI System Partition, so one disk starts with UEFI or a BIOS; `make disk`, `diskinit` | done |
| The installer for layout 3; layout 2 (MBR) disks kept, updated, or converted with `--erase` | done |
| `e1000d`: the 82574 (QEMU's `e1000e`, with MSI-X) and the I217/I218/I219 | done (I219 untried) |
| `rtl8168d`: Realtek RTL8111/8168 and RTL8101/8102 | done (untried) |

Tried in VirtualBox (BIOS and EFI, SATA and NVMe) and QEMU (OVMF, NVMe, `e1000e`). Not yet on a real PC: the checklist is in `docs/install.md`, "Trying a real PC".

### Real-PC bring-up (done)

The known reasons a real PC might not start, removed, and a way to learn what happened on one that still does not. See `docs/boot.md`.

| Item | Status |
|---|---|
| A relocatable kernel: GRUB may load it at any 2 MiB boundary up to 3 GiB | done |
| All the RAM, above 4 GiB too: zones, DMA below 4 GiB, the direct map with 1 GiB pages | done |
| The clock from the HPET or the ACPI PM timer, the tick from the local APIC timer (the PIT only as a fallback); sound and VMMDev drivers poll when legacy interrupts are unrouted | done |
| Every SATA disk and NVMe SSD (`sata0-7`, `nvme0-3`), several controllers; the other disks' volumes mounted at boot | done |
| A readable panic screen with a backtrace, and a crash record kept in RAM across a restart, saved by `crashsave` | done |
| `hwreport` and Settings > Hardware Report: the PC's devices, memory map, ACPI tables and log onto a USB stick; a safe-mode boot entry; `nogpu` | done |

Tried in VirtualBox (BIOS and UEFI, up to 6 GiB, several disks, the kernel loaded high) and QEMU (OVMF and SeaBIOS, up to 8 GiB, several AHCI and NVMe controllers). Not yet on a real PC.

### Localization (done)

The system and its apps in the user's language: English, German, French and Hungarian (the translations machine-written, to be checked by native speakers). See `docs/localization.md`.

| Item | Status |
|---|---|
| `libintl.so`: gettext-compatible lookups (plurals, contexts, GNU `.mo` catalogs), checked against glibc (`make intl-check`) | done |
| The pipeline: a domain per program or pack, `make pot`, catalogs compiled and checked at build time, packs carry their own | done |
| Numbers, sizes, dates and times in the language's way (`intl_number`, `intl_date`, ...) | done |
| The desktop, the login and lock screens, forms (`.ui` through xgettext), dialogs, launchers | done |
| The system's programs; app titles and descriptions in manifests | done |
| Lua apps (`sys.gettext`), the Markdown editor; LeptOS GP with a font that has the accents | done |
| Links and NetSurf through `LANG`, which applaunch now gives every app | done |

### Multimedia (done)

Video, OpenGL and what they need underneath. FFmpeg and dav1d are vendored unmodified and built with their own assembly. OpenGL is our own. See `docs/video.md` and `docs/opengl.md`.

| Item | Status |
|---|---|
| The kernel keeps each thread's AVX registers (XSAVE); `avxtest` | done |
| OpenGL 1.1 in software, our own (`libGL.so.1`): the pipeline, textures, lighting, display lists, selection, feedback, evaluators; `gltest` against GL's rules | done |
| OpenGL post-processing (`lglSetPost`): per-pixel effects, FXAA, bloom, blur, depth of field and fog, a program's own pass; `LEPTOS_GL_POST`; gears' presets | done |
| GLU (`libGLU.so.1`): matrices, mipmaps, quadrics | done |
| OpenGL in SDL 2 (SDL loads `libGL.so.1` with `dlopen`, which now handles libraries with thread-locals); the Gears demo; GL in the devkit | done |
| FFmpeg 9.1 as seven shared libraries, `ffmpeg` and `ffprobe` (LGPL); NASM 3.02 vendored for its assembly; newlib's newer maths; test clips decoded exactly as on Linux (`make media-samples`) | done |
| dav1d 1.5.5 (`libdav1d.so.7`): AV1 in FFmpeg | done |
| The Video Player: `ffplay` on SDL 2 as `ffplay.lapp`, with a wrapper that picks the file and reports files it cannot play | done |

Tried in VirtualBox: a 720p H.264 clip plays without dropping a frame, and 1080p HEVC drops one frame in 125.

### Jukebox (done)

| Item | Status |
|---|---|
| Lua `audio` 1.1: `audio.load` decodes sound files, `audio.levels` gives peaks and a spectrum (an FFT in C); `gfx` 1.5: `gfx.wait` over several windows, `gfx.theme`, `w:uifont`, windows opened at a place; `sys.dir` | done |
| The player window: a stream kept topped up, time and spectrum as heard, seek, pause, shuffle, repeat, volume, keys | done |
| The playlist window: selection, scrolling, keys, Add files / Add folder, M3U open and save | done |
| `jukebox.lapp`: settings and the last playlist per user, file types, a desktop icon, hu/de/fr | done |
| `libaudiodec` 1.1: decoding a stream through a read callback | done |
| Lua `audio` 1.2: `audio.radio` (libcurl and the decoder in threads, ICY song titles, never waiting) and `audio.resolve` (M3U, PLS); `radioserve`, a pretend station for the tests | done |
| Internet radio in the Jukebox: a Radio tab, built-in and own stations, LIVE, the song playing, Connecting / Buffering | done |
| An equalizer in the Jukebox: 10 bands (`audio.eq` in C), preamp with Auto, built-in and own presets | done |

### System patches

Signed `.lpatch` files that take an installed system from one release to the next. See `docs/patching.md`.

| Item | Status |
|---|---|
| The format (a zip: `mimetype`, manifest, whole files, `SHA256SUMS` signed), a patch key of its own, `make release` and `make patch` on the build machine, `make patch-check` | done |
| `lpatch`: info, apply (check, stage, back up, commit), history, trusted keys; `patchtest` at boot | done |
| `lpatch recover` at boot finishes an interrupted patch; `lpatch rollback` undoes the last one | done |
| A new kernel and boot modules: versioned boot directories, two GRUB entries | done |
| The System Update window (`sysupdate`): Update, History (undo), Keys; opens `.lpatch` from Files; hu, de, fr | done |
| A full round in a VM: install 2027.1, patch to 2027.2 from the window, restart, the previous entry, undo | done |

### The shell and the core tools

A command line to work and script in: the shell language and the everyday text, file and system tools.

| Item | Status |
|---|---|
| Pipes between processes (in the pty service), close-on-exec, regex/fnmatch/glob in libc | done |
| The shell language: quoting, variables, globbing, `;` `&&` `||` `&`, pipelines, redirections, here-documents; `waitpid` for any child and without waiting (`shtest` at boot) | done |
| Scripts: `if`, `while`, `until`, `for`, `case`, functions with `local`, `( )` `{ }`, `$(...)`, `$((...))`, `test`/`[`, `read`, `.`, `eval`, `getopts`, `set -e`, `~/.shrc`; `#!` in `posix_spawn` for every program | done |
| The interactive line: editing, history in `~/.sh_history`, Tab completion of commands and paths, Ctrl-C, `PS1` | done |
| Text tools: grep, sed, sort, uniq, wc, head, tail, cut, tr, tee, xargs, nl, seq, printf (also built into sh) | done |
| File and system tools: find, diff, patch, install, awk, less, tar, gzip/gunzip/zcat, bzip2, xz (expands), zip/unzip, ps, df, du, date, uname, env, which, stat, cmp, ... | done |
| Tests at boot (`shtest`: the language, every tool, a script), `docs/shell.md`, `docs/commands.md` | done |

### Everyday desktop apps

The apps a desktop user reaches for every day. PDF is left out: the one engine in C, MuPDF, is AGPL.

| Item | Status |
|---|---|
| The mouse wheel, from the drivers to every window; the Image Viewer (zoom, a folder's pictures, turn, slideshow); gfx 1.6 images | done |
| `popen`/`system` in libc, `io.popen` and `os.execute` in Lua; Archives, for zip, tar and gzip | done |
| The Text Editor 2.0: selection, the clipboard, undo/redo, find and replace, go to line, line numbers, syntax colours; Shift/Ctrl/Alt with arrows and F-keys in the Terminal on request | done |
| Screenshots: PrtSc for the screen, Alt+PrtSc for a window, Shift+PrtSc to choose where; PNG writing in libimage, `gfx.screenshot` in Lua | done |
| Screen lock: Super+L, a clock on the lock screen, an idle lock set in the Display settings (off by default) | done |
| `docs/desktop.md`: the desktop, its menu and every global key, with each app's page | done |

### Removable storage (done)

Sticks, cards and discs, as other systems write them. See `docs/usb.md`, `docs/fat.md` and `docs/cdrom.md`.

| Item | Status |
|---|---|
| USB storage in `xhcid`: Bulk-Only Transport, SCSI, card readers' LUNs, 4K sectors; `usbstor` serves each unit as `usb0`..`usb7` with its partitions | done |
| FAT12/16/32 and exFAT: the `fatfs` server and `mkfs.fat` on ChaN's FatFs (vendored unmodified); FAT and exFAT in `disks` and the Disks window | done |
| A stick is mounted when it comes (FAT owned by the user at the screen) and the desktop offers to open it; eject from `disks`, Files and the Disks window, without a password for the user at the screen | done |
| SATA CD/DVD drives (ATAPI in `ahcid`, `satacd`: `cd0`..`cd3`) and the `isofs` server: ISO 9660 with Rock Ridge and Joliet; a disc is mounted when it comes | done |
| USB CD/DVD drives: `cd4`..`cd7`, discs noticed as they come and go | done |
| `mkiso` (ISO 9660 + Rock Ridge + Joliet images), `imgdev` (an image as a block device) | done |
| `burn`: drive commands through the block device (`BLOCK_SCSI`), blanking, writing CD-R/RW, DVD±R/RW and DVD-RAM | done (untried on a real drive) |

### Game controllers (done)

Game pads for SDL games, Lua games and Doom, set up per user. See `docs/gamepads.md`.

| Item | Status |
|---|---|
| A HID report descriptor parser; HID pads and joysticks in `xhcid`; Xbox One/Series (GIP) and Xbox 360 (XInput) controllers | done (Xbox Series tried in VirtualBox) |
| The pad service in `inputd`: list, state, watch, rumble; the `pads` command | done |
| PlayStation pads (DualShock 4, DualSense) and mappings in SDL's syntax for other pads | done (untried on real pads) |
| SDL 2 joysticks and game controllers with rumble; the SDL demo and Doom play with a pad | done |
| Lua `gfx` 1.8 pads; LeptOS GP steers with a stick, throttle and brake on the triggers | done |
| Settings > Game Controllers: a live view, dead zones, calibration, remapping, a rumble test; applied by `inputd` for every program | done |

### Gaming layer (done)

Time played, achievements and a place to see them, for every game, kept locally. See `docs/games.md`; making a game: `docs/porting-games.md`.

| Item | Status |
|---|---|
| A notification service (`notifyd`, `gfx_notify`, the `notify` command): toasts over any window | done |
| Time played: `applaunch` records each session of a pack marked `"game": true` | done |
| `libgame.so` (`<lgame.h>`) and Lua `require "game"`: achievements, stats, save folders; an unlock shows a toast with its badge | done |
| Achievements in LeptOS GP (9) and Doom (11, watched from outside the unmodified engine) | done |
| Devkit game templates (C with SDL 2, Lua) | done |
| The Games app; the full-screen couch view for a pad; Super+G over a running game | done |

### Signals (done)

POSIX signals between processes, process groups and sessions, job control on terminals and in the shell, and signals for single threads. See `docs/signals.md`.

| Item | Status |
|---|---|
| The kernel's signals: actions, default actions at send time, blocked and pending sets, handlers through a frame on the user stack, interrupted waits, CPU faults as SIGSEGV/SIGFPE/SIGILL/SIGBUS | done |
| The C library: `sigaction`, `kill`, `raise`, `sigprocmask`, `sigsuspend`, `alarm`/`setitimer`, `SA_RESTART`, SIGPIPE, `waitpid` with signals | done |
| Process groups and sessions (`setpgid`, `setsid`, `posix_spawn` attributes); `ps` shows PGID, SID and stopped processes; `kill -- -PGID` | done |
| Terminals: Ctrl+C, Ctrl+\, Ctrl+Z, SIGWINCH, SIGHUP, SIGTTIN/SIGTTOU for background jobs, `tcsetpgrp` | done |
| The shell: jobs as process groups, Ctrl+Z, `jobs`, `fg`, `bg`, `kill %n`, `wait %n`, `trap` | done |
| Per-thread signals: `pthread_kill`, `pthread_sigmask`, `sigwait`, `sigwaitinfo`, `sigtimedwait` | done |

### Daemons (done)

Background programs: a daemon manager, its command and Settings panel, and daemons in C and Lua with start, stop, pause and resume events. See `docs/daemons.md`.

| Item | Status |
|---|---|
| `svcd` and `/etc/daemons`: start at boot, `after`, restart policies, logs in `/var/log/daemons`, a user per daemon; the `daemon` command | done |
| Pause and resume (SIGTSTP/SIGCONT); `libdaemon.so` (`<ldaemon.h>`): on_start/stop/pause/resume, timers, watched descriptors; `pkg install` writes a daemon pack's file there | done |
| Lua daemons: `lua-daemon` packs, `require "daemon"` | done |
| Settings > Daemons | done |

### Engines from the DevKit (done)

What game engines such as Quake II and Quake III Arena need, so their ports in the LeptOS DevKit build and play (the ports live there), and building ports on LeptOS itself. See `docs/porting-games.md`.

| Item | Status |
|---|---|
| Holding the pointer: `WIN_CAPTURE` and `WIN_WARP` in the display server, `gfx_capture_pointer`, SDL's relative mouse mode, `SDL_ShowCursor`, `SDL_WarpMouseInWindow`; VirtualBox switches to relative movements meanwhile | done |
| OpenGL extensions engines look for: point parameters, compiled vertex arrays, generated mipmaps, `GL_ADD`, edge clamp, BGRA | done |
| The LAN: `getifaddrs`, `if_nametoindex`, broadcasts reaching this machine too, longer UDP queues | done |
| `docs/porting-games.md`: porting an engine | done |
| Build tools on LeptOS (`patch`, `install`, `awk`, `xz` and `bzip2` for `tar`), `leptos-cc` on TinyCC, the DevKit's ports built and installed on the machine by a DevKit app (`docs/tinycc.md`, `docs/devkit-ports.md`) | done |

### Firewall

A stateful firewall in `netd`, with rules per program and no questions asked. See `docs/firewall.md`.

| Item | Status |
|---|---|
| The rule engine: TCP connections, UDP flows and pings followed; in drop, out allow, pings answered; allow, drop, reject; `/etc/firewall.conf`, counters, the log | done |
| `fw`: status, rules with their counters, add, insert, delete, on and off, apply, reload, recent blocks | done |
| Rules for an app, a program file or a user (the kernel keeps each process's program file) | done |
| Settings > Firewall: on and off, the defaults, the rules with their counters, recent blocks, Apply through sudo | done |
| The tray: `fw N` after blocks, a click opens the panel; a port scan is a notification | done |
| Protection: forged sources, a SYN flood limit per address, port scans noticed, ping on or off | done |

## Design Decisions

- Kernel console is kept for boot and panic output. The framebuffer driver runs in user space.
- The filesystem is writable, so logs are stored on the drive.
- Drivers and filesystems are user-space code. No storage drivers in the kernel.
- The POSIX layer covers only what the planned apps use. Threads came later (for SDL 2), and signals between processes later still (`docs/signals.md`).
- Software rendering on the framebuffer, OpenGL 1.1 included. No GPU acceleration in the first release. The graphics card drivers are VMware SVGA II (VirtualBox VMSVGA) and Intel integrated graphics (display 7 to 10, 12 and 13), which builds on the mode the firmware set rather than setting modes from nothing.
- Sound drivers are user-space programs behind one PCM protocol. The playback service `audiod` mixes and resamples with its own code. Sound files are decoded by `libaudiodec.so` (dr_mp3, dr_flac and libvorbis inside or below it).

## Open Items

- Real AMD or NVIDIA GPU support is a separate later project. It would need a Unix compatibility layer and is not in this plan.
- The first real PC: the I219 and RTL8168 drivers and the Intel display backend are untried on hardware (`docs/install.md`, "Trying a real PC").
- Writing discs: `burn` has not met a real drive (emulators have none that writes); `burn write -dummy` first (`docs/cdrom.md`).
- Known risks on real PCs: no I/O APIC, so a PCI device without MSI on a line above 15 is polled. A PC that does not start well: safe mode and `hwreport` (`docs/install.md`).
- Secure Boot: LeptOS is unsigned. Signing would need a shim signed by Microsoft or the user's own keys enrolled in the firmware.
