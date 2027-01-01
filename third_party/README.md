# Third-party code

The code listed here is not in this repository. `fetch.py` downloads the
original releases, takes what LeptOS uses, applies our changes and compares
every file with the one LeptOS was built with:

```
python3 third_party/fetch.py            # before the first build: about 90 MB
python3 third_party/fetch.py --check    # is everything there?
```

| File | What |
|---|---|
| `sources.json` | where each package comes from, and which of its folders go where |
| `files.sha256` | every file and its SHA-256 (`sha256sum -c files.sha256` works, too) |
| `patches/` | our changes, one file per changed package: SDL2 and TinyCC |

To take a newer release: change its address in `sources.json`, put the new
files' sums into `files.sha256`, and run `fetch.py`. `make` asks for
`fetch.py` whenever `files.sha256` has changed.

A new directory here also needs a row in `docs/licenses.md` and an entry in
`tools/mklicenses.sh`, which puts its licence text on the image: the build
stops without them.

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `newlib/` | C library for the POSIX layer | 4.6.0.20260123 | https://sourceware.org/pub/newlib/newlib-4.6.0.20260123.tar.gz | Mixed permissive licenses: see `newlib/COPYING.NEWLIB` and `newlib/COPYING.LIBGLOSS` |

The files are unmodified copies of the release tarball. The tarball's
SHA-512 checksum, as published in https://sourceware.org/pub/newlib/sha512.sum:

```
ffa16d6465c0b429264c46395fa760fbcf072d3ff86e87330ba1f483efcfe66393ef83b03932759444a0ebeaef94d3ca58a59e91ab7b97b2a6ac6be2e7589657  newlib-4.6.0.20260123.tar.gz
```

LeptOS's own additions (system call stubs, build scripts) live outside
this directory, so upgrading means replacing `newlib/` with a new release.

## cJSON

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `cJSON/` | JSON parser and printer | 1.7.19 | https://github.com/DaveGamble/cJSON, tag `v1.7.19`, commit `c859b25da02955fef659d658b8f324b5cde87be3` | MIT: see `cJSON/LICENSE` |

Only `cJSON.c`, `cJSON.h` and `LICENSE` are taken, unmodified (line endings
LF, as in the repository). SHA-256:

```
298581a04a36c0165da4b0aade235c23088cb2faa58651d720ea2f3706ed0b0d  cJSON.c
25b0145150d500498e4d209cec69c18c42cf818bffcc54690be3b895a2a16dee  cJSON.h
a36dda207c36db5818729c54e7ad4e8b0c6fba847491ba64f372c1a2037b6d5c  LICENSE
```

It is built as a static library for POSIX apps (`src/user/Makefile`): an
app links only what it uses, apps that do not use it pay nothing.

## expat

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `expat/` | XML parser | 2.11.0 | https://github.com/libexpat/libexpat/releases/download/R_2_11_0/expat-2.11.0.tar.xz | MIT: see `expat/COPYING` |

The `.c` and `.h` files of the tarball's `lib/` directory, `COPYING`,
`AUTHORS` and `README.md`, unmodified. The tarball's SHA-256, as GitHub
gives it for the release:

```
61e7614b602201c28a189dafee78f5bceaee192bbde46a930752ff09cf5542fa  expat-2.11.0.tar.xz
```

`src/user/lib/expat/expat_config.h` is what its `configure` would write.

## miniz

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `miniz/` | deflate, inflate and ZIP files (Lua's `zip` module, libgit2, `lpatch`) | 3.0.2 | https://github.com/richgel999/miniz | MIT: see `miniz/LICENSE` |

The release's single `miniz.c` and `miniz.h`, unmodified. They
are those of https://github.com/richgel999/miniz/releases/download/3.0.2/miniz-3.0.2.zip.

## Lua

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `lua/` | The Lua language: interpreter and standard libraries | 5.5.1 | https://www.lua.org/ftp/lua-5.5.1.tar.gz | MIT: see the notice at the end of `lua/lua.h` |

The `.c` and `.h` files of the tarball's `src/` directory, unmodified,
except `luac.c` (the separate compiler, not needed). The tarball's SHA-256,
as published on https://www.lua.org/ftp/:

```
1c4b4068d67061f2a2231ad2b5422e77acea1487ea9890f6320af614f4373dce  lua-5.5.1.tar.gz
```

Built as a static library for POSIX apps (`src/user/Makefile`), from every
file but `lua.c` (the stand-alone interpreter, built as its own program).
It is configured only by compiler flags, never by editing `luaconf.h`, so
upgrading means replacing `lua/` with a new release. No `LUA_USE_POSIX`:
Lua then keeps to ISO C, and `io.popen` and C modules report "not
supported". Lua's C code recurses deeply (up to 200 nested C calls), so an
app using it asks for a larger stack with `posix_stack_size` (see
`src/user/posix/posix.c`).

## Doom (doomgeneric)

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `doom/` | The Doom engine, platform code reduced to six functions | doomgeneric | https://github.com/ozkl/doomgeneric | GPLv2: see `doom/LICENSE` |

The engine `.c`/`.h` files of commit
`e257a09527062bfb986b6e5e0780839b6cbd5b71`, unmodified, as the project's own bare-OS build
(`Makefile.soso`) lists them -- the other platforms' entry files
(`doomgeneric_sdl.c`, `_xlib.c`, `_win.c`, ...) are left out. Built as a
static library for POSIX apps; the LeptOS backend that drives it (a window,
keyboard, timers) is the app `src/user/apps/doom/`. See `doom/README.md`.

The game data (a WAD) is **not** here: it is the user's own file, dropped at
`src/drive/doom1.wad` (the shareware `doom1.wad`), and git-ignored. The
commercial `doom.wad` must not be used.

## dr_libs (dr_mp3, dr_flac)

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `dr_libs/` | Single-file MP3 and FLAC decoders | dr_mp3 0.7.4, dr_flac 0.13.4 | https://github.com/mackron/dr_libs: `dr_mp3.h` at commit `aec2dd20667f` ("dr_mp3: Version 0.7.4"), `dr_flac.h` at commit `806ee9ada8ca` ("dr_flac: Version 0.13.4") | Public domain (Unlicense) or MIT No Attribution, your choice: see the end of each file |

Only the two headers are taken, unmodified. SHA-256:

```
f5c8020eeebb79877184432efdd2651f24869f5bb8f379d45450fd0aed1ee915  dr_mp3.h
b8078eeb5d523502eb7964508cd7ec8450bc79d383bec90aa17fd9e2fefd9c24  dr_flac.h
```

The implementations are compiled once, in `src/user/lib/audiodec.c`
(`/lib/libaudiodec.so`, which `play` uses), with their API made static so
the library exports only its own `audiodec_*` functions. The released versions are used, not the repository's
newer, unreleased `master`.

## TinySoundFont

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `tsf/` | SoundFont 2 synthesizer (single header) | v0.9, commit `790a219810cb` (2025-06-05; the project has no tagged releases) | https://github.com/schellingb/TinySoundFont | MIT: see the notice at the top of `tsf.h` |

Only `tsf.h` is taken, unmodified. SHA-256:

```
70d55963c98f60ebb81518eaa1f25d46888d5180eb5f5289fd6b74ffc177d197  tsf.h
```

Compiled once, in `src/user/apps/doom/music.c` (Doom's music).

## TimGM6mb SoundFont

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `timgm6mb/` | A small General MIDI SoundFont (6 MB; about 20 MB of memory once loaded) | 1.3 | Debian's source package `timgm6mb-soundfont_1.3.orig.tar.gz` (https://deb.debian.org/debian/pool/main/t/timgm6mb-soundfont/), SHA-256 `af8f3a00e416dfb262bcaa904a1c84df04a51b72bbc1313aed012bc754bdf99b` as listed in its `.dsc` | GPL-2: see `timgm6mb/copyright` (Debian's copyright file, with the author's statement on the samples) and `timgm6mb/COPYING` |

`TimGM6mb.sf2` is unmodified. SHA-256:

```
c5378b62028c920cb11e4803327983fee2f2cdff5dc89c708e39da417e51c854  TimGM6mb.sf2
```

It ships only inside the Doom pack (`share/doom/`), next to the GPLv2 engine
it plays music for. Chosen over FluidR3 (MIT) because FluidR3's samples need
about 490 MB once loaded, far beyond this system's memory.

## stb

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `stb/` | `stb_image.h` (image loading, inside `/lib/libimage.so`), `stb_truetype.h` (TrueType fonts) | stb_image v2.34, stb_truetype v1.28 | https://github.com/nothings/stb | Public domain (or MIT): see the end of each file |

Unmodified: `stb_image.h` from commit
`1da9ade1e66195252114f5da497f244704a6c58d`, `stb_truetype.h` from
`9f755b604db3492df2cbeb39bf84b81e3e3932e3`.

## Mbed TLS

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `mbedtls/` | TLS 1.2/1.3 (Mbed TLS) and its crypto library (TF-PSA-Crypto, in `mbedtls/tf-psa-crypto/`) | 4.1.2 (LTS) | https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-4.1.2/mbedtls-4.1.2.tar.bz2 | Apache-2.0 OR GPL-2.0-or-later: see `mbedtls/LICENSE` |

A subset of the release tarball, unmodified: `LICENSE`, `README.md`,
`include/`, `library/` and, from `tf-psa-crypto/`, `LICENSE`, `include/`,
`core/`, `dispatch/`, `platform/`, `utilities/`, `extras/` and
`drivers/builtin/` (the generated files ship in the tarball). Left out:
tests, programs, docs, scripts, the CMake files and the optional
`everest`/`p256-m` drivers. LeptOS's configuration is in
`src/user/lib/mbedtls/` (two files read after the upstream defaults); the
platform functions it needs (entropy, a millisecond clock) are in
`src/user/lib/tls.c`. The tarball's SHA-256, as published with the release
(`mbedtls-4.1.2-sha256sum.txt`):

```
392215e5e4846df04e2f4c4516079303bd73edde837d8f3e68fb4d4d7ddf0126  mbedtls-4.1.2.tar.bz2
```

## CA certificates

| File | What | Version | Source | License |
|---|---|---|---|---|
| `cacert/cacert.pem` | The root certificates Mozilla trusts for TLS servers, as PEM (113 certificates) | "Certificate data from Mozilla as of Thu Dec 3 04:12:02 2026 GMT" | https://curl.se/ca/cacert.pem | MPL-2.0 (Mozilla's certdata.txt) |

Unmodified; installed as `/etc/ssl/certs/ca-certificates.crt`. Update it
by downloading the file again. SHA-256, as published at
https://curl.se/ca/cacert.pem.sha256:

```
e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12  cacert.pem
```

## Time zone rules (derived, not vendored)

| File | What | Version | Source | License |
|---|---|---|---|---|
| `src/zoneinfo/zones.txt` | Each time zone's current POSIX TZ rule (419 zones) | tzdata 2026f | https://data.iana.org/time-zones/tzdata-latest.tar.gz (`tzdata2026f.tar.gz`) | Public domain (the tz database's `LICENSE`) |

Not kept here: `tools/mkzones.sh` compiles the unpacked tzdata with the
build machine's `zic` and writes the last line of each zone's file (the
TZif footer) into `src/zoneinfo/zones.txt`, which is committed. The
archive used, SHA-256:

```
01b4a91cec5167ed48c11e8ab78f2048cead78ce94b0cafcad0ae8c5a3044d3d  tzdata2026f.tar.gz
```

## libgit2

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `libgit2/` | The git library: repositories, objects, the index, diffs, branches, clone/fetch/push over HTTP(S) | 1.9.7 | https://github.com/libgit2/libgit2/archive/refs/tags/v1.9.7.tar.gz | GPL-2.0 with a linking exception: see `libgit2/COPYING` |
| `libgit2/deps/pcre2/` | Regular expressions (PCRE2), for config and diff patterns | 10.47 (as bundled) | the same tarball | BSD-3-Clause: see `deps/pcre2/LICENCE.md` |
| `libgit2/deps/llhttp/` | HTTP response parser | 9.2.1 (as bundled) | the same tarball | MIT: see `libgit2/COPYING` |
| `libgit2/deps/xdiff/` | The diff algorithms, from git | as bundled | the same tarball | LGPL-2.1-or-later: see the headers |

A subset of the release tarball: `COPYING`, `README.md`, `include/`,
`src/libgit2/`, `src/util/` (without the Windows code and the hash backends
of other platforms) and, from `deps/`, `llhttp/`, `xdiff/` and the PCRE2
sources libgit2 builds. Left out: tests, examples, docs, the CLI, the CMake
files, `deps/zlib` (miniz stands in, through `src/user/lib/libgit2/zlib.h`),
`deps/ntlmclient` and the other optional dependencies. There is no CMake
step: `src/user/lib/libgit2/` holds the configuration it would have made
(`git2_features.h`, `experimental.h`, `pcre2/config.h`).

No local changes. The tarball's SHA-256:

```
1a4fbe7589e814777ae76b64734ad80f4ecad22cd33a22682a2aaea4ae5375e7  libgit2-1.9.7.tar.gz
```

## Links

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `links/` | The Links web browser (text mode) | 2.30 | http://links.twibright.com/download/links-2.30.tar.bz2 | GPL-2.0: see `links/COPYING` (the sources also allow linking with OpenSSL) |

A subset of the release tarball, unmodified: the C sources and headers,
the `.inc` tables (translations, character sets, the built-in CA list),
`COPYING`, `README`, `AUTHORS`, `KEYS` and the manual page `links.1`.
Left out: the C++ files of BeOS/Haiku/AtheOS, the build system (configure,
Makefiles: `src/user/Makefile` builds it), `intl/` (the translation
sources: `language.inc` is already made from them), docs, pictures, and
`font_inc.c` (7 MB of fonts for the graphics mode only; it comes back with
that). There is no configure step: `src/user/lib/links/config.h` holds what
it would have found. HTTPS goes through `src/user/lib/ossl`, the OpenSSL
API over Mbed TLS.

Upstream publishes no checksum. The SHA-256 of the tarball used:

```
c4631c6b5a11527cdc3cb7872fc23b7f2b25c2b021d596be410dadb40315f166  links-2.30.tar.bz2
```

## curl (libcurl)

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `curl/` | libcurl, the URL transfer library (for NetSurf) | 8.24.0 | https://curl.se/download/curl-8.24.0.tar.xz | curl (MIT-style): see `curl/COPYING` |

A subset of the release tarball, unmodified: `COPYING`, `README`,
`RELEASE-NOTES`, `include/curl/` and the `.c`/`.h` files of `lib/`. Left
out: the curl command (`/bin/curl` is ours, on `src/user/lib/httpc.c`),
docs, tests, scripts and the build systems. There is no configure step:
`src/user/lib/curl/curl_config.h` holds what it would have found (http and
https only, Mbed TLS 4 through curl's own backend, the blocking resolver).

The tarball is signed by Daniel Stenberg (key
`27EDEAF22F3ABCEB50DB9A125CC908FDB71E12C2`; `gpg --verify` said "Good
signature"). Its SHA-256:

```
fc2186817a3966cc99567da5d7284bcd5ed0538d654a634f666ebeeeebe4b174  curl-8.24.0.tar.xz
```

## NetSurf's libraries

| Directory | What | Version | License |
|---|---|---|---|
| `netsurf/libwapcaplet/` | interned strings | 0.4.3 | MIT |
| `netsurf/libparserutils/` | character sets, input streams | 0.2.5 | MIT |
| `netsurf/libhubbub/` | the HTML5 parser | 0.3.8 | MIT |
| `netsurf/libdom/` | the DOM, with its hubbub binding | 0.4.2 | MIT |
| `netsurf/libcss/` | CSS parsing and selection | 0.9.2 | MIT |
| `netsurf/libnsutils/` | base64, time, endianness | 0.1.1 | MIT |
| `netsurf/libnspsl/` | the public suffix list | 0.1.7 | MIT; its `src/psl.inc` is made from Mozilla's list, MPL 2.0 |
| `netsurf/libutf8proc/` | Unicode normalisation and case | 2.4.0-1 | MIT and the Unicode data license: see `LICENSE.md` |
| `netsurf/libnsgif/` | the GIF decoder | 1.0.0 | MIT |
| `netsurf/libnsbmp/` | the BMP and ICO decoder | 0.1.7 | MIT |

Each library's license text is in its own `COPYING` (`LICENSE.md` for
utf8proc). All come from the NetSurf 3.11 source bundle,
https://download.netsurf-browser.org/netsurf/releases/source-full/netsurf-all-3.11.tar.gz:

```
4dea880ff3c2f698bfd62c982b259340f9abcd7f67e6c8eb2b32c61f71644b7b  netsurf-all-3.11.tar.gz
```

Each library is a subset, unmodified: `include/`, `src/` and the license.
Two keep the generator inputs from `build/` (libparserutils: `Aliases`,
`make-aliases.pl`; libhubbub: `Entities`, `make-entities.pl`), and libdom
keeps `bindings/hubbub/`. Left out: tests, examples, docs and NetSurf's own
build system. `src/user/Makefile` builds them instead, generating what
upstream's Makefiles generate, into the build directory and never here:
the charset alias and entity tables (perl), hubbub's element table
(gperf) and libcss's property parsers (`css_property_parser_gen.c`, run
on the build machine).

## NetSurf

| Directory | What | Version | License |
|---|---|---|---|
| `netsurf/netsurf/` | the NetSurf web browser: core and framebuffer frontend | 3.11 | GPL-2.0 (with an OpenSSL linking exception): see `netsurf/netsurf/COPYING` |
| `netsurf/libnsfb/` | NetSurf's framebuffer library | 0.2.2 | MIT: see `netsurf/libnsfb/COPYING` |

Both come from the same NetSurf 3.11 source bundle as the libraries above
(same checksum). They are subsets, unmodified.
- `netsurf/` keeps `COPYING`, `README.md`, the `content/`, `desktop/`,
  `utils/`, `include/` and `frontends/framebuffer/` sources, the
  resources (`resources/`, `frontends/framebuffer/res/`, and the
  throbber images that the framebuffer frontend takes from
  `frontends/gtk/res/throbber/`) and `tools/`. The build compiles
  `convert_image` and `split-messages` from `tools/` and runs them on the
  build machine. The other tools are not used. The other frontends are
  left out (GTK's code, RISC OS, Amiga, Windows, ...), and so are the test
  suite, docs and the build system.
- `libnsfb/` keeps `include/` and `src/` and drops the tests. Of its
  surfaces, only the RAM surface is built (NetSurf uses it for bitmaps).
  The window surface is ours, in `src/user/apps/netsurf/leptos_surface.c`.

`src/user/Makefile` builds them from upstream's source lists. A
hand-written `src/user/lib/netsurf/testament.h` replaces the script that
records the builder's details. See `docs/netsurf.md`.

## zlib

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `zlib/` | deflate compression (gzip for curl, NetSurf's Messages, PNG) | 1.4 | https://zlib.net/zlib-1.4.tar.gz | zlib: see `zlib/LICENSE` |

The library's `.c`/`.h` files from the release tarball, unmodified, with
`LICENSE` and `README`. Left out: contrib, examples, tests and the build
systems. The tarball is signed by Mark Adler (key
`5ED46A6721D365587791E2AA783FCD8E58BCAFBA`; `gpg --verify` said "Good
signature"). Its SHA-256:

```
02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584  zlib-1.4.tar.gz
```

## libpng

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `libpng/` | the PNG reference library | 1.6.59 | https://download.sourceforge.net/libpng/libpng-1.6.59.tar.xz | PNG Reference Library License v2: see `libpng/LICENSE` |

A subset of the release tarball, unmodified: the library's 15 `.c` files,
its headers, `LICENSE`, `README` and `AUTHORS`, plus
`scripts/pnglibconf.h.prebuilt`, which the build copies to
`pnglibconf.h` (upstream's default configuration). It also keeps
`pngtest.png`, the image of upstream's own test, which `imgtest` decodes.
Left out: contrib, the SIMD code (ARM, Intel, ...), the tests, the
programs and the build systems.

Upstream publishes no signature for this release. To check the tarball,
the vendored files were compared with the `v1.6.59` tag on
https://github.com/pnggroup/libpng and were identical. The SHA-256:

```
d80dd2a38a37f803cb9b6ac7b14bd6e74ddc3b654780a8380bdf93523fdb4389  libpng-1.6.59.tar.xz
```

## libjpeg (IJG)

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `libjpeg/` | the Independent JPEG Group's JPEG library | 9f | https://www.ijg.org/files/jpegsrc.v9f.tar.gz | IJG (permissive): see `libjpeg/README`, "LEGAL ISSUES" |

This software is based in part on the work of the Independent JPEG Group.

A subset of the release tarball, unmodified: the library's sources (the
`LIBSOURCES` of its Makefile, with the `jmemnobs.c` memory manager), its
headers, `README`, `change.log` and `jconfig.txt`, and the reference
images of its own test (`testorig.jpg`, `testprog.jpg`, `testimg.ppm`),
which `imgtest` decodes. Left out: the cjpeg/djpeg/jpegtran programs,
the other memory managers, docs and the build systems. There is no
configure step: `src/user/lib/jpeg/jconfig.h` holds what it would have
found.

Upstream publishes no checksum or signature. The SHA-256 of the tarball
used:

```
04705c110cb2469caa79fb71fba3d7bf834914706e9641a4589485c1f832565b  jpegsrc.v9f.tar.gz
```

## FreeType

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `freetype/` | the FreeType font engine (`/lib/libfreetype.so`; NetSurf's text) | 2.15.0 | https://download.savannah.gnu.org/releases/freetype/freetype-2.15.0.tar.xz | FreeType License (FTL) or GPL-2.0: we take the FTL, and GPL-2.0 for NetSurf, whose licence it is; see `freetype/LICENSE.TXT` and `freetype/docs/FTL.TXT` |

Portions of this software are copyright © 2026 The FreeType Project
(https://freetype.org). All rights reserved.

A subset of the release tarball, unmodified: `LICENSE.TXT`, `README`,
`docs/FTL.TXT`, `docs/GPLv2.TXT`, `include/`, and the sources of the
modules that are built: `base`, `autofit`, `truetype`, `sfnt`,
`psnames`, `smooth`, `raster`, `cache`, `type1`, `cff`, `cid`,
`type42`, `pfr`, `winfonts`, `pcf`, `bdf`, `psaux`, `pshinter`, `sdf`,
`svg`, `lzw`, and `gzip/ftgzip.c` alone (it uses LeptOS's zlib, not the
copy FreeType carries). Each directory without FreeType's own build files
(`module.mk`, `rules.mk`). Left out: Apple's HVF driver (it needs Apple's
HVF library), bzip2, the validators (`gxvalid`, `otvalid`), the debug
logger (`dlg`), the tools, tests and the build systems. LeptOS's configuration is
`src/user/lib/freetype/leptos_ftoption.h` and `leptos_ftmodule.h`.
FreeType picks them up through its own hooks (`FT_CONFIG_OPTIONS_H`,
`FT_CONFIG_MODULES_H`).

The tarball is signed by Werner Lemberg (key
`E30674707856409FF1948010BE6C3AAC63AD8E3F`; `gpg --verify` said "Good
signature"). Its SHA-256:

```
93cd47eb719c325107f2d3cf087d06299e944c3b48a40b55537302304dea1dd5  freetype-2.15.0.tar.xz
```

## libogg and libvorbis (Xiph.Org)

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `libogg/` | the Ogg container (`/lib/libogg.so`) | 1.3.6 | https://downloads.xiph.org/releases/ogg/libogg-1.3.6.tar.xz | BSD-3-Clause: see `libogg/COPYING` |
| `libvorbis/` | the Vorbis audio codec, file reader and encoder (`/lib/libvorbis.so`, `libvorbisfile.so`, `libvorbisenc.so`) | 1.3.7 | https://downloads.xiph.org/releases/vorbis/libvorbis-1.3.7.tar.xz | BSD-3-Clause: see `libvorbis/COPYING` |

Subsets of the release tarballs, unmodified. libogg: `COPYING`,
`AUTHORS`, `CHANGES`, `README.md`, `include/ogg/` (`ogg.h`, `os_types.h`,
`config_types.h.in`) and `src/` (`bitwise.c`, `framing.c`,
`crctable.h`). libvorbis: `COPYING`, `AUTHORS`, `CHANGES`,
`include/vorbis/` and `lib/` (the sources, `books/` and `modes/`), without
its build files and the three tuning tools (`barkmel.c`, `tone.c`,
`psytune.c`). Left out: the build systems, documentation, examples and
tests. The `config_types.h` libogg's configure would write is
`src/user/lib/ogg/ogg/config_types.h`; the build is `src/user/mk/ogg.mk`.

Both SHA-256 sums are as published in
https://downloads.xiph.org/releases/ogg/SHA256SUMS and
https://downloads.xiph.org/releases/vorbis/SHA256SUMS. libvorbis's
tarball is signed by Ralph Giles (key
`B7B00AEE1F960EEA0FED66FB9259A8F2D2D44C84`, expired since; `gpg --verify`
said "Good signature"); libogg 1.3.6 has no signature on the server.

```
5c8253428e181840cd20d41f3ca16557a9cc04bad4a3d04cce84808677fa1061  libogg-1.3.6.tar.xz
b33cc4934322bcbf6efcbacf49e3ca01aadbea4114ec9589d1b1e9d20f72954b  libvorbis-1.3.7.tar.xz
```

## libwebp

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `libwebp/` | the WebP image format: codec, container reader and writer, sharpyuv (`/lib/libwebp.so`, `libwebpdemux.so`, `libwebpmux.so`, `libsharpyuv.so`; NetSurf's WebP images) | 1.6.0 | https://storage.googleapis.com/downloads.webmproject.org/releases/webp/libwebp-1.6.0.tar.gz | BSD-3-Clause: see `libwebp/COPYING`, with Google's patent grant in `libwebp/PATENTS` |

A subset of the release tarball, unmodified: `COPYING`, `PATENTS`,
`AUTHORS`, `README.md`, `NEWS`, the `.c` and `.h` files of `src/dec`,
`src/demux`, `src/dsp`, `src/enc`, `src/mux`, `src/utils`, `src/webp`
(the public headers) and `sharpyuv/`. Left out: the build systems, the
command-line tools and examples, `imageio`, `extras`, the documentation,
tests and the Android, iOS, JavaScript and SWIG bindings. The build is
`src/user/mk/webp.mk`.

The tarball is signed by the WebP release signing key
(`6B0E6B70976DE303EDF2F601F9C3D6BDB8232B5D`, "WebP release signing key
<webp-discuss@webmproject.org>"; `gpg --verify` said "Good signature").
Its SHA-256:

```
e4ab7009bf0629fd11982d4c2aa83964cf244cffba7347ecd39019a9e38c4564  libwebp-1.6.0.tar.gz
```

## TinyCC

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `tinycc/` | Tiny C Compiler: compiler, assembler, linker (`/lib/libtcc.so`, `/bin/tcc`) | 0.9.28rc, `mob` branch at commit `1ee24ceb4be6d75f8056ab3b23564a2250b824ca` (2026-12-14) | https://repo.or.cz/tinycc.git | LGPL-2.1 (see `tinycc/COPYING`; `RELICENSING` lists the parts also under other terms) |

The last release, 0.9.27, is from 2017; all work since is on the `mob`
branch, which is what distributions ship. A subset of that commit, with two
changes (`patches/tinycc.patch`: a string in parentheses for an array, and
`alloca(0)`): `COPYING`, `README`, `RELICENSING`, `VERSION`, `Changelog`,
the top-level `.c`, `.h` and `.def` files (all targets; only x86-64 is
built), `include/` and `lib/`. Left out: `tests`, `win32`, `examples`, the
documentation sources, `configure` and the `Makefile` (our build is
`src/user/mk/tcc.mk`, the configuration `src/user/lib/tcc/config.h`). It
comes from git, not a signed tarball: the commit id is the record.

## libffi

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `libffi/` | calling C functions described at run time, and closures (`/lib/libffi.so`) | 3.8.3 | https://github.com/libffi/libffi/releases/download/v3.8.3/libffi-3.8.3.tar.gz | MIT: see `libffi/LICENSE` |

A subset of the release tarball, unmodified: `LICENSE`, `README.md`,
`libtool-version` (the library's version, which `mk/libversions.mk`
follows), from `include/` `ffi.h.in`, `ffi_common.h`, `ffi_cfi.h` and
`tramp.h`, from `src/` `prep_cif.c`, `types.c`, `raw_api.c` and
`java_raw_api.c`, and from `src/x86/` the x86-64 files (`ffi64.c`,
`unix64.S`, `ffiw64.c`, `win64.S`, `ffitarget.h`, `internal64.h`,
`asmnames.h`). Left out: the other architectures, the 32-bit x86 port,
`closures.c`, `tramp.c` and `dlmalloc.c` (LeptOS's closure memory is
`src/user/lib/ffi/leptos_closures.c`: see `docs/libffi.md`), `debug.c`,
the testsuite, the documentation and the autotools, MSVC and Xcode build
files. The build is `src/user/mk/ffi.mk`, the configuration
`src/user/lib/ffi/fficonfig.h`.

The release has no signature. Its SHA-256, as GitHub lists it for the
release asset (and as computed on download):

```
ec4eced49619165c5a18a66b00a0a501250e74eb1b0e7b6547c8beabf95a98e2  libffi-3.8.3.tar.gz
```

## Monocypher

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `monocypher/` | public-key cryptography: Ed25519, X25519, BLAKE2b, ChaCha20-Poly1305 (`/lib/libmonocypher.so`; the signing tools, `pkg`) | 4.0.3 (2026-06-15) | https://monocypher.org/download/monocypher-4.0.3.tar.gz | CC0-1.0 or BSD-2-Clause, either: see `monocypher/LICENCE.md` |

A subset of the release tarball, unmodified: `LICENCE.md`, `AUTHORS.md`,
`README.md`, `CHANGELOG.md` and `src/` (`monocypher.c`, `monocypher.h`, and
in `src/optional/` the Ed25519 and SHA-512 files). Left out: the tests,
the documentation (man pages), the makefile and the scripts. The build is
`src/user/mk/monocypher.mk`.

The release is not signed. The download page publishes its SHA-512 and
BLAKE2b-512, which match the tarball:

```
40904ada5c7ee4f7741733e38b69a30a4b0561cbffba5ffe7c2dce16136d540251ec0d9056ff606510d3b5b708fb8a40db7e0870d4a0b2dc17ba2bfb880f8965  monocypher-4.0.3.tar.gz (SHA-512)
5c586019e8e78ce6fb70f73f4ded10c852335138394b22fb704d0b4379edfc1adaea342f0e4c4b8c52fcf053df401d1fe47812ee5cb5062813de19fc51f8ae93  monocypher-4.0.3.tar.gz (BLAKE2b-512)
```

## DejaVu fonts

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `dejavu/` | DejaVu Sans, Sans Bold, Sans Mono, and Serif in four styles | 2.37 | https://github.com/dejavu-fonts/dejavu-fonts/releases/download/version_2_37/dejavu-fonts-ttf-2.37.tar.bz2 | Bitstream Vera license (DejaVu's changes are public domain): see `dejavu/LICENSE` |

All seven files carry "Version 2.37". `DejaVuSans-Bold.ttf` and the four
Serif files are identical to those in the release tarball above.
`DejaVuSans.ttf` and `DejaVuSansMono.ttf` are older additions and differ
byte for byte from that tarball, though they report the same version.
They are those of Debian's and Ubuntu's package `fonts-dejavu-core` 2.37-1,
and so is `LICENSE`. The tarball's
SHA-256:

```
fa9ca4d13871dd122f61258a80d01751d603b4d3ee14095d65453b4e846e17d7  dejavu-fonts-ttf-2.37.tar.bz2
```

## fonts

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `fonts/liberation/` | Sans, Serif, Mono: as wide as Arial, Times New Roman, Courier New | 2.1.5 | https://github.com/liberationfonts/liberation-fonts/releases (`liberation-fonts-ttf-2.1.5.tar.gz`) | OFL-1.1: see `fonts/liberation/LICENSE` |
| `fonts/carlito/` | as wide as Calibri | commit `605c9f29dd5770762bd7ee8ea8ac4ae7664b2b7b` | https://github.com/google/fonts, `ofl/carlito/` | OFL-1.1: see `fonts/carlito/OFL.txt` |
| `fonts/racingsansone/` | Racing Sans One, for LeptOS GP | commit `f583a0d67fdc38fb9d4ee3fa937a9efe6d2f3012` | https://github.com/google/fonts, `ofl/racingsansone/` | OFL-1.1: see `src/packs/leptgp/OFL.txt` |
| `fonts/caladea/` | as wide as Cambria | commit `336a529cfad3d103d6527752686f8331d13e820a` | https://github.com/huertatipografica/Caladea, `fonts/ttf/` | OFL-1.1: see `fonts/caladea/OFL.txt` |

The Documents pack (`src/packs/docview`) carries them, unmodified, and
the Spreadsheet pack (`src/packs/sheet`) Carlito and Liberation Sans, the
Mail pack (`src/packs/mail`) Liberation: most
office documents name the fonts they stand in for, and lines then break
where the writer's did. SHA-256:

```
7191c669bf38899f73a2094ed00f7b800553364f90e2637010a69c0e268f25d0  liberation-fonts-ttf-2.1.5.tar.gz
ae3cb2dcbc925809dd29d2a44e9802211cab66be541bacbfc9c08c74b27c3742  caladea/Caladea-Bold.ttf
ccabaa7b7e2fdf253d2b1a5fa699dd8a3df8d835a9eb285ad82631a677eb76c0  caladea/Caladea-BoldItalic.ttf
4359a8e24f748b6447b1ff6d7a174febe70961d29f8bb8634b56dacd740a3deb  caladea/Caladea-Italic.ttf
f1e899278b7b4491aba5b6a8253c4b04c050cc59b21865be5c37559a775153cd  caladea/Caladea-Regular.ttf
bb5d20f79b82599ec72983597437373a80f2d2085fa91fc144fd74e876a594db  carlito/Carlito-Bold.ttf
b32928186c119599e03ca6a1ffc680fdcb7fac95772f4b95d989cf6cd3861517  carlito/Carlito-BoldItalic.ttf
0b019225e58d702bfedcbd35c21696769f8ee115cb6343f84c2f240312450d1c  carlito/Carlito-Italic.ttf
f6418f708baede9789daef5d458c0f53d2a888af9820e8062934e504fedc6595  carlito/Carlito-Regular.ttf
8b5cada83e3e4692f624f1b583a069b34e457e07a4210ceddbb1133b3383673e  racingsansone/RacingSansOne-Regular.ttf
```

## hyph-utf8 hyphenation patterns

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `hyph-utf8/` | TeX hyphenation patterns, plain-text form: American English (patterns and exceptions), Hungarian, German (reformed spelling) | tex-hyphen commit `5684c0f51c0b81133db2efbe60a408b4155a3ff5` (2026-02-24) | https://github.com/hyphenation/tex-hyphen, `hyph-utf8/tex/generic/hyph-utf8/patterns/txt/` | per language, see `hyph-utf8/README.md` |

The EPUB reader ships them in its pack (`share/epubreader/hyph/`) and
hyphenates with them (Knuth-Liang). The files are unmodified. SHA-256:

```
0f57318b878b132547ae92db39a6e1d1cf2a05d9008874955d6ecb910007a463  hyph-en-us.pat.txt
5e785c27e151f878c312991d937b5582615b77737ab30bac413d5967d6aa21da  hyph-en-us.hyp.txt
7e0f87d5409c19a1aa772caa51bdfbdb8d1ac8850289783a53aae10ff31dbab1  hyph-hu.pat.txt
0570839683e4843a6210b188e2a586fe06f2b6b73952ec8106a634209d735adb  hyph-de-1996.pat.txt
```

## SDL 2

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `SDL2/` | Simple DirectMedia Layer: windows, input, sound, threads and timers for games and media programs | 2.32.10 | https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-2.32.10.tar.gz | zlib: see `SDL2/LICENSE.txt` |

Taken unmodified: `include/`, and of `src/` the generic core and the
backends LeptOS builds (pthreads, Unix timers and locale, dlopen, the
software renderer, the dummy joystick, haptic, sensor and misc), with the
headers that generic files include from `src/core/linux`, `src/core/unix`,
`src/joystick/hidapi` and `src/joystick/virtual`. The video and audio drivers and the filesystem paths are ours,
in `src/user/lib/sdl2/`, with the build's `SDL_config.h` (docs/sdl2.md).
Two changes, for TinyCC (`patches/SDL2.patch`): `SDL_endian.h` leaves `SDL_Swap16`'s x86-64 assembly
to other compilers (TinyCC has no "Q" constraint), and `SDL_audio.h` packs
`SDL_AudioCVT` there too, as in the library.

For the LeptOS simulator's Windows build (mk/sim.mk, `SIM_HOST=windows`),
also taken unmodified, whole folders from the same tarball: the Windows
backends `src/core/windows`, `src/video/windows`, `src/video/dummy`,
`src/audio/directsound`, `src/audio/winmm`, `src/audio/disk`,
`src/audio/dummy`, `src/thread/windows`, `src/thread/generic`,
`src/timer/windows`, `src/loadso/windows`, `src/locale/windows`,
`src/misc/windows`, `src/filesystem/windows`, and
`src/render/direct3d`, `src/render/direct3d11`, `src/render/direct3d12`
(built with those renderers off: on Windows they always define the
`SDL_RenderGetD3D*Device` functions SDL's dynamic API names). Its
`SDL_config.h` is `src/sim/sdl/SDL_config.h`. LeptOS's own build does not
use them.

The tarball's SHA-256 (it matches the release's published digest):

```
5f5993c530f084535c65a6879e9b26ad441169b3e25d789d83287040a9ca5165  SDL2-2.32.10.tar.gz
```

## OpenGL headers (from Mesa)

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `glheaders/` | `GL/gl.h`, `GL/glext.h`, `KHR/khrplatform.h`: the OpenGL interface, for our own libGL (`src/user/lib/gl`) | Mesa 26.3.2 | https://gitlab.freedesktop.org/mesa/mesa, tag `mesa-26.3.2` (commit `836d3e166a4ca671463fb12fd4d1370e68032863`), `include/` | MIT: the notice at the top of each file |

Only these three headers are taken, unmodified; no Mesa code. `gl.h`
declares the GL 1.0-1.3 functions (ours implements 1.1) and includes
`glext.h`, Khronos's list of extension enums and function types, which
includes `khrplatform.h`. SHA-256:

```
f09313b53505928802f07d1b7fa9d40e7abe7728db389ec8fab348778073e4f1  GL/gl.h
86c4c01c82d2090c38551755851c0efda3acf18f2cce812e7a6ca93347110743  GL/glext.h
7b1e01aaa7ad8f6fc34b5c7bdf79ebf5189bb09e2c4d2e79fc5d350623d11e83  KHR/khrplatform.h
```

| File | What | Version | Source | License |
|---|---|---|---|---|
| `glheaders/GL/glu.h` | the GLU interface, for our own libGLU (`src/user/lib/glu`) | Mesa GLU 9.0.3 | https://gitlab.freedesktop.org/mesa/glu, tag `glu-9.0.3` (commit `a2b96c7bba8db8fec3e02fb4227a7f7b02cabad1`), `include/GL/glu.h` | SGI Free Software License B 2.0 (X11-style): the notice at the top of the file |

Only the header is taken, unmodified; no GLU code. It declares all of
GLU 1.3; ours implements the matrix helpers, image scaling and mipmaps
(1D and 2D), quadrics and the strings, not the tessellator, NURBS or 3D
mipmaps (a program using those fails to link). SHA-256:

```
3a9992ccc9d672cfdd07ea862431d943a992d04836570c638a733bf15ec62c54  GL/glu.h
```

## FFmpeg

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `ffmpeg/` | Audio and video: decoders, encoders, containers, filters, scaling and resampling (libavutil, libavcodec, libavformat, libavfilter, libavdevice, libswscale, libswresample), and the `ffmpeg` and `ffprobe` tools | 9.1 | https://ffmpeg.org/releases/ffmpeg-9.1.tar.xz | LGPL 2.1 or later: see `ffmpeg/LICENSE.md` (built without `--enable-gpl` or `--enable-nonfree`) |

The release tarball, unmodified, without `tests/ref/` (the reference
outputs of FFmpeg's own test suite, FATE). Built by its own configure and
Makefile (`tools/build-ffmpeg.sh`, `src/user/mk/ffmpeg.mk`; docs/video.md),
with the components that script lists. The tarball's SHA-256, and its
signature (`ffmpeg-9.1.tar.xz.asc`), good, by the FFmpeg release signing
key `FCF9 86EA 15E6 E293 A564  4F10 B432 2F04 D676 58D8`:

```
1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433  ffmpeg-9.1.tar.xz
```

## NASM

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `nasm/` | The Netwide Assembler, built for the build machine (not for LeptOS): FFmpeg's and dav1d's x86 assembly needs a newer one than Ubuntu 20.04's 2.14 | 3.02 | https://www.nasm.us/pub/nasm/releasebuilds/3.02/nasm-3.02.tar.xz | BSD 2-clause: see `nasm/LICENSE` |

The release tarball, unmodified, without `travis/` (its continuous
integration's test data). Built once into the build tree
(`src/user/mk/nasm.mk`); its build runs perl to generate tables, into the
build directory. NASM publishes no checksums or signatures: the tarball's
`version.id` is 3.02 and its `git.id` the `nasm-3.02` tag's commit
(8f1fb545a582c55c69607f457b4d1e71c19b2ecf); against GitHub's archive of
that tag, its files are the same, apart from files the release generates.
A few of its files have CRLF line ends; `.gitattributes` keeps them so.
SHA-256:

```
87336eba53b4acfe917424ab5d500d2b0054d9f5148d35c2273ccf2cfb712f0d  nasm-3.02.tar.xz
```

## dav1d

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `dav1d/` | The AV1 video decoder (libdav1d), which FFmpeg uses for AV1 | 1.5.5 | https://downloads.videolan.org/pub/videolan/dav1d/1.5.5/dav1d-1.5.5.tar.xz | BSD 2-clause: see `dav1d/COPYING` |

The release tarball, whole and unmodified. Upstream builds it with meson
(0.54 or newer; Ubuntu 20.04 has 0.53), so `src/user/mk/dav1d.mk` builds it
with make: the sources, bit-depth templates and x86 assembly its
`meson.build` lists for x86-64, with the configuration meson would write,
by hand, in `src/user/lib/dav1d/`. The tarball's SHA-256 (as VideoLAN's
`dav1d-1.5.5.tar.xz.sha256` gives it), and its signature
(`dav1d-1.5.5.tar.xz.asc`), good, by the VideoLAN release signing key
`65F7 C6B4 206B D057 A7EB  7378 7180 713B E58D 1ADC`. The copy of that
key on keyserver.ubuntu.com expired on 1 August 2026 and the signature is
from 17 November 2026: gpg calls it good but the key expired.

```
ca96b1d0ba3f01f55de7231d775892b64994ba061aaeeaaa4f662a390b3abf9e  dav1d-1.5.5.tar.xz
```

## FatFs

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `fatfs/` | FAT12, FAT16, FAT32 and exFAT: the library the `fatfs` server and `mkfs.fat` are built on | R0.16 (22 July 2025) | http://elm-chan.org/fsw/ff/arc/ff16.zip | FatFs license (1-clause BSD style): see `fatfs/LICENSE.txt` |

From the release zip, unmodified: the library (`source/ff.c`, `ff.h`,
`ffunicode.c`, `diskio.h`), its `00readme.txt` and `00history.txt`, and
`LICENSE.txt`. Their CRLF line ends are kept (`.gitattributes`). Not taken:
the templates the user is meant to replace -- `ffconf.h` (LeptOS's is
`src/user/lib/fatfs/ffconf.h`), `diskio.c` and `ffsystem.c` (LeptOS's glue
is `src/user/lib/fatfs/diskio.c`) -- and the documentation. ChaN publishes
no checksums or signatures. SHA-256:

```
99f7dc1f7e095356e4a9e3dbe29959090d8b948afe2bbc5441e52fdf4b85449e  ff16.zip
dbeae3d7d22dbc070983e31af897fa5e43d29c726a0a240fe9589ffe2ec0ef1e  ff.c
42920ae4d6080bfc2a72d92a9969b5e94eeaff070e5e71d90da9ab6d7d8e158e  ff.h
3f1632c1f1e64b0b683b0d7e51341b9870728f398604869dd8211f1819509a8e  ffunicode.c
1c2b29f53e061c55d43b2e412c3a61320b2621bac7561a05e275514baa44785a  diskio.h
2576183a3e1c2d2f4b3628a7ef93c2f937879698abdd6d554dd718e79062e079  LICENSE.txt
f8e4cd3036f8ac35956dd8d105a519a388306b9190e121bb936b1599c6bda564  00readme.txt
f3645300ebcebcd7a7e0c35035133db697e325d0ad163a549b5ec943f6688883  00history.txt
```

## awk

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `awk/` | The One True AWK, by Aho, Weinberger and Kernighan: `/bin/awk` | 2025-12-25 | https://github.com/onetrueawk/awk, tag `20251225`; taken from Debian's https://deb.debian.org/debian/pool/main/o/original-awk/original-awk_2025-12-25.orig.tar.gz | MIT-like (Lucent): see `awk/LICENSE` |

The sources, `LICENSE`, `FIXES`, `README.md` and the manual page,
unmodified; not its test suite. The build runs bison on `awkgram.y`
(`src/user/apps/awk/app.mk`). The tarball's SHA-256, as Debian's
`original-awk_2025-12-25-1.dsc` gives it:

```
5eb8bb449848b2860ecff1fba09a0429853f849277c7e8fa2825ba4a553af920  original-awk_2025-12-25.orig.tar.gz
```

## bzip2

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `bzip2/` | libbz2, for `bzip2` and `tar` | 1.0.8 | https://sourceware.org/pub/bzip2/bzip2-1.0.8.tar.gz | BSD-like: see `bzip2/LICENSE` |

The library's sources, `LICENSE` and `CHANGES`, unmodified; not its
programs (LeptOS's `bzip2` is `src/user/lib/unz/zcmd.c`), tests and manual.
SHA-256:

```
ab5a03176ee106d3f0fa90e381da478ddae405918153cca248e682cd0c4a2269  bzip2-1.0.8.tar.gz
```

## XZ Embedded

| Directory | What | Version | Source | License |
|---|---|---|---|---|
| `xz-embedded/` | A decoder of `.xz` files, for `xz` and `tar` | commit `52f2742ffcc8e19ad8fed94c03b8b16337b28bd0` (20 November 2026) | https://github.com/tukaani-project/xz-embedded | 0BSD: see `xz-embedded/COPYING` |

The decoder (`linux/lib/xz`, `linux/include/linux/xz.h`), its userspace
configuration and `COPYING`, `README`, `AUTHORS`, unmodified; not the
kernel's build files, the module glue or the example programs. The
features wanted are switched on by compiler flags (`src/user/mk/unz.mk`).
