# The devkit

The devkit is what someone needs to write LeptOS apps on their own Linux
machine (or WSL), without this repository: headers, libraries to link
against, a compiler script, the pack tools, documents, templates, and the
simulator to try Lua apps on that machine or on Windows.

    make devkit          # devkit/ in the checkout
    make devkit-check    # build and pack every template with it

`devkit/` is build output: never edited, never committed (it is in
`.gitignore`). A new build makes it again, so it always matches the
system it was built with.

## What goes into it

| In the devkit | From |
|---|---|
| `include/` | the devroot (`mk/drive.mk`): the same headers `/bin/tcc` compiles with on LeptOS: every library's public headers, with the configuration headers its build used (`pnglibconf.h`, `jconfig.h`, `ogg/config_types.h`, FreeType's options through the devkit's own `ft2build.h`); LeptOS's own in `lept/`, but for those with a library of their own (`gfx.h`, `mgf.h`, `lgame.h`, ...) |
| `lib/pkgconfig/` | `tools/mkpc.sh`: a `.pc` file for each library under its Linux name (`zlib`, `sdl2`, `freetype2`, `libavcodec`, ...); `prefix=${pcfiledir}/../..`, so it works wherever the devkit is |
| `cmake/leptos.cmake` | `src/devkit/cmake`: the CMake toolchain file |
| `lib/` | the devroot's start files (`crt1.o` = `crt0_dyn`), and the stripped shared libraries of `/lib`, as `lib<x>.so` |
| `bin/leptos-cc` | `src/devkit/bin/leptos-cc.in`, with the library order of `mk/libversions.mk` (`SHLIB_LINK_ORDER`, which the system build links with too) |
| `bin/lapp-new` | `src/devkit/bin/lapp-new` |
| `bin/leptos-sim`, `bin/leptos-sim.cmd` | `src/devkit/bin` (the `.cmd` with CRLF line ends, for cmd) |
| `sim/linux`, `sim/windows` | the simulator's builds (`mk/sim.mk`, `src/sim`), by `make devkit-sim` (`tools/mkdevkit.sh --sim`): simkernel and the programs it runs, stripped, without its own tests; a root made afresh from the drive's items (not the build's, which the tests write in), its modes in `root.modes`; and `cc/`, what `leptos-cc --sim` compiles Lua C modules with (`src/sim/cc`). Windows only when MinGW-w64 is installed (`DEVKIT_SIM_HOSTS`) |
| `bin/mkpack`, `bin/packkey` | the build's host tools (`mk/tools.mk`) |
| `templates/` | `src/devkit/templates` |
| `licenses/` | `tools/mklicenses.sh`: the licence texts of other people's work in it (`docs/licenses.md`) |
| `docs/`, `lua/` | `src/devkit/docs`, `src/devkit/lua`, and from `docs/`: `manifest.md`, `gfx_api.md`, `mgf.md`, `lept2d.md`, `office.md`, `sheet.md`, `mail.md`, `pim.md`, `printing.md`, `lua_api.md`, `pack_keys.md`, `tinycc.md`, `form_dialog.md`, `file_types.md`, `threads.md`, `virtual-machines.md`, `sdl2.md`, `opengl.md`, `video.md`, `clipboard.md`, `screenshots.md`, `desktop.md`, `gamepads.md`, `porting-games.md`, `games.md`, `daemons.md`, `sound.md`, `shared_libraries.md`; each also as HTML (`tools/md2html.py`). The devkit's own include `simulator.md`, `libraries.md`, `platform_comparison.md` and `posix.md` (the C library compared with macOS, FreeBSD and Linux) |

`tools/mkdevkit.sh` puts it together in the build tree; `make devkit`
copies that into the checkout. The boot test's packs need the devkit but
not its simulator, so `make iso` builds no simulator. In `devkit/` it
replaces only the files and folders at the top that a devkit put there (the
`.devkit` file lists them). A project made beside them, as the devkit's
README does, stays; something of your own inside `templates/` or another of
the devkit's folders does not.

LeptOS's own headers can be used from C++ (`extern "C"`) and with clang.
What newlib's need for that, `tools/devheaders.sh` changes in
the copies. C++ itself (libc++, `leptos-c++`) comes from the
DevKit repository's ports; `leptos.cmake` uses them when they are there.

## leptos-cc

A shell script around the machine's own gcc and ld: no cross-compiler.
It compiles with the flags of `src/user/Makefile`'s POSIX apps
(`-nostdinc`, the devkit's headers, no PIC, no stack protector) and links
as `src/user/mk/sharedlibs.mk` links a dynamic app: `crt1.o`, the
objects, every library in `SHLIB_LINK_ORDER` with `--as-needed`, and
libgcc. "As needed" makes `-l` options unnecessary: a program records only
the libraries it uses.

gcc for x86-64 Linux defines `__linux__`, as it does for the system's own
build; newlib reacts to it only on 32-bit x86, and LeptOS's `<endian.h>`
is there for the code that tests it. `leptos-cc` also defines
`__LeptOS__`, as `tcc` does.

LeptOS has a `leptos-cc` too, with the same options, on TinyCC
(`src/user/apps/leptos-cc`; `docs/tinycc.md`): change both together. The
DevKit repository's ports and examples that build there, and how:
`docs/devkit-ports.md`.

## Tests

- `make devkit-check` (`tools/devkit-check.sh`) copies the devkit out of
  the repository, makes a project from each template with `lapp-new`,
  builds and packs it with its Makefile (also projects called `myapp2` and
  `2-lib`, names that were trouble once), and checks the results: the C
  programs start through `/lib/ld.so` and need only `libc.so.2` and the
  libraries they use (`libgfx.so.2` and `libintl.so.1` for the window,
  say), every pack has its `SHA256SUMS`; and
  `leptos-cc -c`, two sources, a library of one's own. Then the
  libraries (`src/devkit/check`): every header compiles on its own (a
  list of exceptions, each with its reason, in the script), a program
  with a function from every library links and needs them all, every
  `.pc` file resolves to a library that is there, a program builds with
  pkg-config's flags, and a CMake project builds with the toolchain file
  (when the machine has cmake). The lua-window
  project's `make run` calls `leptos-sim`, the lua-app project's
  `make test` calls `leptos-sim --mount <pack> -- lua --test /apps/<name>`
  (a program on the simulated LeptOS); and `leptos-sim --test` runs
  its pack in each simulator the devkit has (Windows from WSL, its disk
  in the PC's temp folder): the window comes up, a screenshot is taken,
  and on Linux the root's modes are right (`/tmp` 1777). The lua-cmodule
  project's `make test` and `make run` do the same with its C module, on
  both (`leptos-sim.cmd` too), and `leptos-cc --sim` refuses `gfx.h` and
  zlib.
- At boot, `devkittest` (in the tests pack's `sbin`) is a program the
  devkit's `leptos-cc` built, not `src/user`. It checks the C library,
  `posix_stack_size`, libz, libimage and libcjson, then installs
  `dkcounter.lapp` (from the lua-window template), `dkwindow.lapp`
  (c-window), `dkcmod.lapp` (lua-cmodule: a C module by
  `leptos-cc -shared`), `dklib.lapp` (c-libapp: a program with a
  library of its pack's own) and `dksound.lapp` (c-soundcard), all made by the templates' own Makefiles
  and shipped at the drive's root, checks they are mounted and that
  `applaunch` resolves them, runs dkcmod's tests (`lua --test`),
  dklib's program and dksound's card, and removes them.
