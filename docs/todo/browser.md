# A modern browser: Firefox, Chromium or WebKit

As of 31 December 2026. An assessment from LeptOS's documents and source and
from general knowledge of the browsers. Nothing here has been tried: check
versions, sizes and packages before starting.

NetSurf runs no JavaScript ([netsurf.md](../netsurf.md)), so webmail, banking
and video sites do not work. There are three ways to a browser that does.

## Three ways

| Way | Work | What it takes |
|---|---|---|
| **In the Linux app** (`ports/linux` in the DevKit, branch `linux-app`): Alpine Linux in a virtual machine, which offers Firefox and Chromium ready-made | smallest | a screen (for example a VNC server in Linux, shown with the DevKit's `vncview`), sound, more than one processor, more than today's 13 TCP connections at a time |
| **A Linux compatibility layer** for programs already built | very large | Linux's system calls in the kernel, well over a hundred of them; what is listed under "Needed first"; a display server for Linux programs. Other Linux programs could then run too |
| **A native port** | very large, and never finished | most of the same system features, and window, input, font and sound code of our own. The patches have to follow new versions, or security fixes stop |

The Linux app needs a processor with AMD SVM or Intel VT-x
([virtual-machines.md](../virtual-machines.md)) and probably 2 GB or more for
Linux. It has run in emulators only, never on a real processor. The processor
draws everything, so video and WebGL would be slow.

With the compatibility layer, both browsers would at first run without their
sandbox, which relies on further features of Linux. That is unsafe for
everyday browsing.

## Firefox and Chromium compared

The first two ways cost about the same for both. A native port does not:

| | Firefox | Chromium |
|---|---|---|
| Windows and input | no small, separate layer: GTK, or a new one of our own | **better:** a layer made for new systems (Ozone); draws its own buttons and menus |
| WebGL without a graphics card | through Mesa | **better:** brings its own software renderer (SwiftShader) |
| JavaScript engine | SpiderMonkey, not ported | V8: the DevKit's port is 9.4, of 2021, and has to be done again, but its problems are known |
| Building it | **better:** large | much larger: probably around 100 GB of disk and many hours |
| Processes and memory | **better:** many processes | usually more of both |
| Keeping it current | **better:** a long-term version (ESR) with security fixes for about a year | a new version about every month; systems such as FreeBSD carry a large set of patches |
| Websites that work | nearly all | **better:** most sites are tested with it first |

## WebKit

The engine of Safari is made to be built into other programs and is much
smaller than Chromium. Haiku built its own browser on it, so a small system
can. LeptOS would supply the window, the tabs and the downloads.

## Needed first

For the compatibility layer and any native port, and useful to many other
programs ([posix.md](../posix.md), "What is missing"). The version each is
planned for is in [later-versions.md](later-versions.md):

- [ ] shared memory between any processes (only a program and the children it
      forks can have it), and `mmap` of a file with `MAP_SHARED` and
      `PROT_WRITE` (2027.1c; the files 2027.1e)
- [ ] synchronisation between processes (futexes work within one only;
      2027.1c)
- [ ] local sockets (`AF_UNIX`), which can also pass descriptors on
      (2027.1d)
- [ ] `epoll`, or something like it (2027.1b)
- [ ] more open files: a program has 32 (`MAX_FDS`,
      `src/user/posix/syscalls.c`), a browser needs hundreds (2027.1a)
- [ ] perhaps more child processes: 64 for each program
      (`PROCESS_MAX_CHILDREN`, `src/kernel/process/process.h`) (2027.1a)

## Recommendation

1. First, Firefox in the Linux app. It is the lighter of the two, which
   counts in a virtual machine. Chromium can be installed the same way for
   sites that need it.
2. Meanwhile, the list above.
3. For a native browser, look at WebKit before the other two. If it must be
   one of them, Firefox: a browser that cannot keep up with security fixes
   soon becomes unsafe.
