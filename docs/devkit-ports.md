# Building the DevKit's ports on LeptOS

The DevKit repository (<https://github.com/schoffi92/LeptOS-DevKit>) holds
the devkit (`docs/devkit.md`) and, beside it, `ports/` (other people's
programs, built for LeptOS) and `examples/` (apps of our own). Some of
them build on LeptOS itself, with TinyCC. This is what the two sides
agree on: the repository describes each build, LeptOS carries it out.

## Using it

The **DevKit** app (`devkit.lapp`) lists the ports and examples; Update
downloads them, Build and Install do what they say, with the output below.
It is a window over the `devkit` command:

```
devkit update               download the DevKit, or what is new in it
devkit list                 what builds on LeptOS (-a: and what does not, and why)
devkit install sqlite       build it, and what it needs, and install it
devkit install --system nano   its files into /usr/local, not as an app
devkit remove nano          take them out of /usr/local again
devkit build -v sqlite      only build it; -v shows the output
devkit log sqlite           the last build's output
devkit clean sqlite         remove what a build left in its folder
devkit key                  make the signing key and have it trusted, now
```

The DevKit is a git repository in `~/devkit` (`DEVKIT_HOME` names another
folder), which you may change: `devkit update` leaves your changes alone,
and stops if they are in its way. `install` takes a pack that is there
already; `build` always builds again. Downloaded sources and logs are in
`~/.cache/devkit`.

LeptOS started from its ISO keeps its files in memory, with too little
room for most builds: install it, or put `DEVKIT_HOME` on a disk.

### Into the system: /usr/local

`devkit install --system <name>` (in the window: "Install into the
system") does what `make install` does elsewhere: the port's files go to
`/usr/local/bin`, `lib`, `include`, `share` and `etc`, without an app in
`/apps`, a menu entry or a package. Its commands work by name: `PATH` is
`/bin:/usr/local/bin`. `leptos-cc` finds headers and libraries there, as
do `pkg-config` and, after `/lib`, the loader of shared libraries.

- The port is built once more, for that place: its build gets
  `PREFIX=/usr/local`. Only ports whose `leptos.json` says `"prefix": true`
  can do it. What it needs is taken from `/apps` or `/usr/local`, and goes
  into `/usr/local` if it is in neither.
- Copying is root's: `sudo` asks. No key is needed or trusted: `sudo`
  is the consent, so look at what you build.
- `/var/lib/devkit/<name>` lists the files with their SHA-256. A file that
  is there already and is not on the port's own list is never written
  over: then nothing is installed.
- `devkit remove <name>` removes the files on the list, and folders they
  leave empty. A file in `/usr/local/etc` you changed stays; a newer
  version puts its own beside it, as `<file>.new`.
- An app has what these files have not: automatic start as a daemon, a
  file type, its place in the App Manager. Dropbear as a server that
  starts with the computer is installed as an app.

System patches and the System Patcher leave `/usr/local` alone.

### The key

`pkg` installs only packs signed with a key it trusts (`pack_keys.md`).
The first build makes one, `~/.config/leptos/pack.key`, and the first
install copies its public half to `/etc/pkg/keys/local-<user>.pub`, as
root: `sudo` asks. The key has no password, so any program you run could
sign a pack with it; installing one still takes `sudo`. To end the trust,
delete that `.pub` file.

## leptos.json

Each folder with a build has a `leptos.json`. Its fields are described in
the repository's `ports/README.md`, and `ports/check-leptos.py` there
checks them. In short: whether the entry builds on LeptOS (and `why` not),
which ports it needs first, the source's address and SHA-256, the patches,
the build command and the pack it makes.

An entry whose `format` is higher than LeptOS knows is left out of the
list; so is a folder without the file.

## Carrying out a build

For an entry with `on_leptos` true:

1. Each port in `needs` that is not installed is built and installed.
2. The source is downloaded. If its SHA-256 is not the one in the file,
   nothing is unpacked and the build ends there.
3. It is unpacked into a new `upstream/` in the entry's folder, without
   the archive's top folder, and the patches are applied in order with
   `patch -p1`. A patch that does not apply ends the build.
4. The build command runs in the entry's folder, as the user (never as
   root), without a shell in between. Its output is the log. In its
   environment: `PATH` with the `bin` folders of the packs in `needs`,
   and `PACK_KEY`, the machine's own signing key.
5. When it ends with 0, the pack is installed with `pkg install`, which
   needs root and checks the signature as for any pack.

The command and the patches are the repository's: building an entry runs
its author's code with the user's rights, as `make` in any checkout does.
The SHA-256 covers only the source that is downloaded.

make itself has no `needs`: its `build-leptos.sh` compiles everything with
one `leptos-cc` command. The examples need it, and call
`make DEVKIT= lapp`: with an empty `DEVKIT` their makefiles find
`/bin/leptos-cc` and `/bin/mkpack`.

## Which version of the repository

A devkit matches the LeptOS it was built with, so LeptOS takes the newest
version of the repository that is not newer than itself:

- Tags count when they are named after a release: `2027.1`, with a `v`
  before it or not, and with `-2`, `-3`... after it for a later devkit for
  the same release (`2027.1` counts as `-1`). Other tags are ignored.
- Of those, the ones whose release is not above `VERSION_ID` in
  `/etc/os-release` are kept. The parts are compared as numbers: 2027.10
  is newer than 2027.9.
- The highest release is taken, and of that the highest `-N`.
- When no tag is left, the branch `main` is taken.

`devkit choose <version>` is this rule alone: it reads tags from its
input, one a line, and prints the one it would take.

Not every release has a tag: LeptOS 2027.3 takes `2027.2-2` if there is
no `2027.3`.

## What does not build there

LeptOS has a C compiler only, so C++ (libc++, clang, V8, CMake) is out.
`configure` and CMake do not run there either, but every port in C builds
without them: its `build-leptos.sh` has the list of sources, and a
`config-leptos.h` in the repository what `configure` found out. The
DevKit's `ports/README.md` says how those are renewed. What is left is
marked as not building: C++, and Go and Rust, whose compilers run on the
PC.

A build starts the compiler once for each source file, so large ports take
a while: the PDF reader and Python are the longest, some 4 minutes each.

## Files

| File | |
|---|---|
| `src/user/apps/devkit/devkit.c` | the command, over `git`, `curl`, `tar`, `patch`, `minisign`, `pkg` and `sudo` |
| `src/user/apps/devkitwin/devkitwin.c`, `src/packs/devkit/` | the app (MGF): it runs the command on a pseudo-terminal and reads `devkit list --tab` |

`shtest` runs the command at boot, on a small DevKit it makes itself.
