# The LeptOS simulator

LeptOS's own programs, built for a PC, running on a host "kernel":
developers try their apps on Linux or Windows before they try them on
LeptOS. The developer's side is in the devkit (`make devkit`): its
`bin/leptos-sim`, `make run` in the Lua templates, and the guide,
`src/devkit/docs/simulator.md`.

| File | |
|---|---|
| `simkernel.c` | the kernel: processes, mailboxes, calls, names, spawn/wait/watch/kill, users, shared memory, the process list, the kernel log; the LeptOS kernel's rules and limits (`src/kernel/process`) |
| `ratsim.c` | `libratsim`: a host program's system calls. `rat.h` built with `RAT_SIM` sends them here; this asks simkernel, or does it alone (clock, sleep, memory, futexes, random bytes) |
| `simproto.h` | the requests between the two |
| `simhost.h`, `simhost_posix.c`, `simhost_win32.c` | what the two need from the PC's system, for Linux and for Windows: local sockets, named shared memory, starting and ending programs, futexes, the clock, memory and random bytes |
| `sdl/SDL_config.h` | SDL 2's configuration for the Windows build (SDL's own, less joysticks, haptics, sensors, GPU renderers and OpenGL) |
| `init/siminit.c` | pid 1: starts the file system, simscreen, inputd, display, clipd, ptyd, audiod and simsound, then the program or a Lua app, and ends with it |
| `screen/simscreen.c` | the PC window (SDL 2): the monitor, keyboard and mouse; the PC's clipboard |
| `display/gpu_sim.c` | the display server's backend for simscreen (`simscreen.h`) |
| `fs/simfs.c` | the file system: a folder on the PC served with LeptOS's fs protocol and rules |
| `fs/simfs_win32.c`, `fs/simfs_win32.h` | simfs's file calls on NTFS: modes in a data stream of each file, symbolic links as marker files, the names Windows refuses, POSIX delete and rename |
| `simport.h` | the few POSIX calls siminit and the test drivers make that Windows's C library has not |
| `posix/simlx.c`, `posix/lxhost.h`, `posix/include/spawn.h` | LeptOS's whole POSIX layer (`src/user/posix`) on the host, for every LeptOS program: its start, `mkstemp` and `glob` on it, the few newlib names it needs |
| `posix/lxstdio.c`, `posix/include/stdio.h` | the layer's stdio: `FILE` on LeptOS's descriptors (its files, pipes, terminals), the same on Linux and Windows |
| `posix/win/`, `posix/lxwin.c` | Windows: the POSIX headers MinGW has not (LeptOS's types, `struct stat`, `open`'s flags...), and what newlib gives LeptOS's programs and MinGW's C library has not (`signal`, `setenv`, `stpcpy`...); newlib's own `glob`, `fnmatch`, regex and `getopt` are built with the layer |
| `lua/simradio.c` | `audio.radio`, `audio.resolve` until the simulator has the network: a station that cannot be reached |
| `lua/simdl.c`, `lua/simdl.h` | Lua C modules: the `dlopen` Lua's `require` calls, which loads the copy built for the PC |
| `cc/simcc`, `cc/mkcc.sh` | the compiler for such modules (`leptos-cc --sim`), and what makes its folder: headers, the names to change, what a module may take |
| `sound/simsound.c` | the sound card: plays audiod's mix through SDL audio (keeps time alone if the PC has no sound) |
| `mkroot.sh` | the sim root from the drive's items |
| `simpng.h` | PNGs of screen captures, for the tests |
| `test/simtest.c` | the kernel's tests |
| `test/simgfx.c` | a window through libgfx on the simulated screen: pixels, frame, keys, the pointer, screen modes |
| `test/simfstest.c` | the file system as user jack: owners, permissions, reading and writing, links, stdio, mounts |
| `test/luafs/` | a Lua app run from its folder: Lua's `io` and `os` on LeptOS's files, `io.popen` and `os.execute` through its sh |
| `test/luacmod/` | Lua C modules: the boot test's own, one on the simulated files, and what must be refused |
| `test/simcalc.c` | the Calculator pack, run as applaunch runs it and typed into |
| `test/simdriver.c` | drives an app from the script in its folder (`driver.txt`): wait for a window, type, keys, screenshots, file checks |
| `test/luadlg/` | the dialogs (message, input, save, colour) and the clipboard, from Lua |
| `test/luaterm/` | a terminal app (`"terminal": true`) in LeptOS's Terminal |
| `test/luash/` | LeptOS's sh in a Terminal, started from Lua and typed into |

How it fits together:

- `simkernel program args...` starts the program as pid 1 (root), as the
  LeptOS kernel starts init, and ends when it does.
- Every thread of a simulated program has its own connection to
  simkernel (a Unix socket, on Windows too: AF_UNIX, Windows 10 1803 and
  later), so a thread blocked in `receive` or `call` holds up no other.
- `spawn` gets the program's bytes, as on LeptOS, and runs them as a host
  process: on Linux from memory (memfd), on Windows from a file in the
  temp folder, removed when it ends. On Windows the programs are in a job
  that ends with simkernel.
- Shared memory is host shared memory (`shm_open`; Windows: named file
  mappings), named and counted by simkernel, so a window's pixels cost no
  copying.
- A program sees LeptOS's environment, plus the few host variables the
  display and sound need to reach the PC's (`DISPLAY`, `WAYLAND_DISPLAY`,
  `XDG_RUNTIME_DIR`, `SDL_*`...; on Windows `SystemRoot`, `TEMP`...).
- Windows (`make sim SIM_HOST=windows`, MinGW-w64, SDL 2 built from
  `third_party/SDL2`): every program, the same sources. LeptOS's are
  built on `posix/win`'s headers with MinGW's own POSIX names left out
  (`NO_OLDNAMES`), so `open` and `struct stat` are LeptOS's; programs
  keep LeptOS's names (no `.exe`); a program that crashes prints its
  stack (module + offset, for `addr2line`). The root is a folder on NTFS,
  with its modes beside it in `root.modes`.

The screen: `simscreen` is to the display server what a graphics card
is, a framebuffer in shared memory it shows in a window; to the rest of
LeptOS it is the hardware around the display. Keys and mouse buttons go
to LeptOS's own `inputd` as a driver feeds them (PC set-1 scancodes by
their place on the keyboard, so LeptOS's keyboard layout applies), the
pointer's place to the display server as `WIN_POINTER`, as VirtualBox's
mouse integration does. LeptOS's `display.c` and `inputd.c` are built
unchanged; `src/user/lib` is built for the host as `libleptos.a` (on the
POSIX layer, for LeptOS's programs) and `libleptos-host.a` (for the
simulator's own parts, which work on the PC's files).

The files: the sim root (`$(BUILD_DIR)/sim/linux/root`) is LeptOS's `/`,
a folder made from the drive's files (`mkroot.sh`: everything but the
programs) and kept from run to run, so what an app saves stays. `simfs`
serves it as LeptOS's fs server does, with its permissions, its sticky
`/tmp`, its handles and RatFS's limits; owners come from the place (a
file under `/home/<user>` is that user's, the rest root's), as the PC's
files all belong to one user. Three `simfs` serve `/`, `/dev` and `/proc`
behind LeptOS's own `mountd`; packs are served by LeptOS's own `packfs`.
LeptOS's programs are built on LeptOS's POSIX layer (below), so `fopen`
goes through LeptOS's fs client, its mounts and permissions, as on
LeptOS; the sources stay unchanged. Who owns a file made outside a home is kept in
`root.owners`, beside the root, from run to run.

Dialogs, the terminal, the clipboard: gfx.c starts a dialog by reading
`/bin/msgbox` (filedlg, inputbox, formdlg, props, fontbake) from the file
system, so the simulator's own builds of them are in the root's `bin/`,
stripped (gfx.c's buffer for one is 192 KiB; programs are linked with
`--gc-sections`, as LeptOS's are). A terminal app runs in LeptOS's
Terminal on LeptOS's ptyd; a program started there finds its pty in
`RAT_FDS`, and the POSIX layer puts its descriptors 0-2 on it. LeptOS's
clipd holds the clipboard; simscreen copies text between it and the PC's.

LeptOS's programs on LeptOS's own POSIX layer: the shell and its tools
(ls, cp, rm, tar, gzip, zip, grep, sed, ...), Lua, display, inputd,
mountd, packfs, audiod, clipd, ptyd, the Terminal and the dialogs. The
layer (`src/user/posix`: descriptors, pipes, terminals, `posix_spawn`,
`opendir`, `popen`, users) is compiled against the host's headers, then
every name it defines is given the prefix `lx_` with objcopy, in the layer
and in the programs built on it, so a tool's `open` is LeptOS's, not the
host C library's. `simlx.c` does what LeptOS's start does (RAT_FDS,
RAT_CWD, RAT_UMASK); `lxstdio.c`, built and renamed with the layer, is a
small stdio of its own on LeptOS's descriptors (the program's `stdio.h`
is `posix/include/stdio.h`; formatting into memory stays the host's).
In Lua, `io.popen` and `os.execute` run LeptOS's sh,
which finds the tools in the root's `/bin`, as on LeptOS.

C modules: a pack's `.so` is LeptOS's, so the module's source is compiled
again for the PC by `simcc`, and its names changed as the tools' are
(`fopen` is `lx_fopen`). What it takes from the simulator's `lua` (Lua's
API, the `lx_` names: `cc/exports.txt`) goes through a table `simcc` puts
in it, a jump and a slot for each name; `simdl.c` loads it with the PC's
`dlopen` or `LoadLibrary` and fills the slots. So `lua` exports nothing,
and it does not matter that on Windows it runs under a new file name each
time, which an import library could not know. `siminit --cmodules DIR`
gives `simdl.c` the folder, as `LEPTOS_SIM_CMODULES`.

Sound: LeptOS's audiod mixes, unchanged; simsound attaches to it as its
sound card and plays the mix through SDL audio, so the Lua `audio`
module (LeptOS's luaaudio.c and libaudiodec: WAV, MP3, FLAC, Ogg Vorbis)
sounds as on LeptOS. `make sim-check` also runs LeptOS's own boot
self-tests: the sound module, the gfx ones, and the editor's, the archive
manager's, the image viewer's and the music player's `--test`
(`siminit --mount` mounts their packs).

Run something: `simkernel siminit [options] program [args...]`, from
`$(BUILD_DIR)/sim/linux` and its `bin/`. Or a Lua app, as applaunch
starts one (`/bin/lua --pack /apps/<name> <script>`, as jack):

    simkernel bin/siminit --lapp myapp.lapp           # a pack
    simkernel bin/siminit --app path/to/myapp         # its folder, as it is

Options: `--as UID`, `--lang CODE` (e.g. `hu`), `--root DIR`,
`--screen WxH`, `--scale N`; `--cmodules DIR` for Lua modules in C;
`--driver PROGRAM` runs a test beside the app
(as root, given the app's pid and mount point).

Build: `make sim` (into `$(BUILD_DIR)/sim/linux`; needs SDL 2's
development files, `apt install libsdl2-dev`), `make sim-check` (with
SDL's dummy video driver: no window on the PC needed).

For Windows, from WSL: `make sim SIM_HOST=windows` (into
`$(BUILD_DIR)/sim/windows`; needs MinGW-w64, `apt install
mingw-w64`), `make sim-check SIM_HOST=windows`: the same checks, on
Windows. The build is copied to a folder on the PC's own disk
(`SIM_WIN_DIR`, by default `%TEMP%\leptos-sim`: WSL's disk has
neither the Unix sockets nor the file streams the Windows programs
need) and run there through WSL's interop; its screenshots are left in
that folder.
