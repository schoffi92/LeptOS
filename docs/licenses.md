# Licences: other people's work in LeptOS

What in this repository, or on the LeptOS image, comes from somebody else:
where it is from, which part of LeptOS it affects, and its licence. How
each source was taken (checksums, what was left out) is in
`third_party/README.md`. The licence texts themselves decide; this list
only points to them, and it is not legal advice.

LeptOS's own code is under the **GPL-2.0-or-later** (`LICENSE`), with an
exception for programs that use LeptOS through its headers, libraries, Lua
modules and calls: they may have any licence. The devkit's templates may be
used with no condition at all.

## 1. Copyleft: the licence reaches our own code

Our files in the third column are linked into one program with GPL code,
so that program as a whole can only be passed on under the GPL, with its
source.

| Source | Licence | Our code it affects | Ends up in |
|---|---|---|---|
| Doom engine, doomgeneric: `third_party/doom` (https://github.com/ozkl/doomgeneric) | GPL-2.0-or-later (file headers; text: `LICENSE`) | `src/user/apps/doom/` (`doom.c`, `sound.c`, `music.c`, `achieve.c`) | the Doom pack |
| Links 2.30: `third_party/links` (http://links.twibright.com) | GPL-2.0, may be linked with OpenSSL: `COPYING` | `src/user/apps/links/leptos.c`, `src/user/lib/links/config.h` | the Links pack |
| NetSurf 3.11: `third_party/netsurf/netsurf` (https://www.netsurf-browser.org) | GPL-2.0 only, may be linked with OpenSSL: `COPYING` | `src/user/apps/netsurf/` (`leptos_surface.c`, `leptos_text.c`, `leptos_theme.c`), `src/user/lib/netsurf/testament.h` | the NetSurf pack |

GPL and LGPL code that does **not** reach our programs, as long as its own
conditions are met:

| Source | Licence | Why, and what it asks | Used by |
|---|---|---|---|
| libgit2 1.9.7: `third_party/libgit2` (https://github.com/libgit2/libgit2) | GPL-2.0 with a linking exception: `COPYING` | programs may link it under any licence; changes to libgit2 itself stay GPL. | `src/user/apps/git`, `src/user/lib/libgit2` |
| xdiff (from git): `third_party/libgit2/deps/xdiff` | LGPL-2.1-or-later: its headers | part of libgit2 | the same |
| FFmpeg 9.1: `third_party/ffmpeg` (https://ffmpeg.org) | LGPL-2.1-or-later: `LICENSE.md`, `COPYING.LGPLv2.1`. Built without `--enable-gpl`, so its GPL files are not in the build | shared libraries a user can replace; the source must be offered | `libav*.so`, `libsw*.so`, `ffmpeg`, `ffprobe`, the ffplay pack, `src/user/apps/videoplay` |
| TinyCC 0.9.28rc: `third_party/tinycc` (https://repo.or.cz/tinycc.git) | LGPL-2.1: `COPYING`; parts also MIT: `RELICENSING` | as FFmpeg | `libtcc.so`, `/bin/tcc`, `src/user/lib/tcc` |
| TimGM6mb SoundFont 1.3: `third_party/timgm6mb` (Debian's `timgm6mb-soundfont`) | GPL-2.0: `copyright`, `COPYING` | data beside the program, not linked | the Doom pack (its music) |
| GRUB 2: **not in the repository**, Debian's, taken from the build machine by `mk/disk.mk` and `mk/iso.mk` (https://www.gnu.org/software/grub/). For 2027.1: version 2.12-9+deb13u4, source at https://snapshot.debian.org/package/grub2/2.12-9%2Bdeb13u4/ | GPL-3.0-or-later | a separate program that starts the kernel; whoever passes on an image must say where its exact source is: `/usr/share/licenses/grub.txt` does, with the build machine's version | every ISO, and `/usr/lib/grub` for the installer |
| libgcc: **not in the repository**, from the build machine's gcc | GPL-3.0 with the GCC Runtime Library Exception | the exception allows it in programs under any licence | small parts in `libc.so` and programs |

## 2. Permissive libraries

These ask that the copyright notice and licence text go along with copies.

| Source | Licence | Our code that uses it | Ends up in |
|---|---|---|---|
| newlib 4.6.0: `third_party/newlib` (https://sourceware.org/newlib/) | many BSD- and MIT-style notices: `COPYING.NEWLIB`. The GPL/LGPL parts are for other systems and are not built | `src/user/posix`, `tools/build-newlib.sh`; its regex, `glob`, `fnmatch` (BSD, Henry Spencer and Berkeley) also in the Windows simulator (`src/sim/posix/win`) | `libc.so`: every POSIX program |
| Lua 5.5.1: `third_party/lua` (https://www.lua.org) | MIT: end of `lua.h` | `src/user/apps/lua`, `src/user/mk/lua.mk` | `liblua.so`, `/bin/lua`, the simulator, the devkit |
| cJSON 1.7.19: `third_party/cJSON` (https://github.com/DaveGamble/cJSON) | MIT: `LICENSE` | `src/user/mk/cjson.mk`; manifests and Lua's JSON | `libcjson.so` |
| expat 2.11.0: `third_party/expat` (https://github.com/libexpat/libexpat) | MIT: `COPYING` | `src/user/mk/expat.mk`; office documents | `libexpat.so` |
| miniz: `third_party/miniz` (https://github.com/richgel999/miniz) | MIT: `LICENSE` | `src/user/lib/libgit2/zlib.h`, Lua's zip module, `src/user/mk/miniz.mk` | Lua, git |
| zlib 1.4: `third_party/zlib` (https://zlib.net) | zlib: `LICENSE` | `src/user/lib/unz`, `src/user/lib/image.c`, `src/user/apps/unzip` | `libz.so` |
| bzip2 1.0.8: `third_party/bzip2` (https://sourceware.org/bzip2/) | bzip2 (BSD-style): `LICENSE` | `src/user/lib/unz` | `bzip2`, `tar` |
| XZ Embedded: `third_party/xz-embedded` (https://github.com/tukaani-project/xz-embedded) | 0BSD: `COPYING` | `src/user/lib/unz` | `xz`, `tar` |
| Mbed TLS 4.1.2: `third_party/mbedtls` (https://github.com/Mbed-TLS/mbedtls) | Apache-2.0 **or** GPL-2.0-or-later: `LICENSE` | `src/user/lib/tls.c`, `src/user/lib/ossl`, `src/user/lib/mbedtls` | `libtls.so` |
| Monocypher 4.0.3: `third_party/monocypher` (https://monocypher.org) | CC0-1.0 **or** BSD-2-Clause: `LICENCE.md` | `src/user/lib/minisig.c`, `age.c`, `sshsig.c`; `pkg`, `lpatch` | `libmonocypher.so` |
| curl 8.24.0: `third_party/curl` (https://curl.se) | curl (MIT-style): `COPYING` | `src/user/lib/curl` (our `/bin/curl` is not curl's) | `libcurl.so`, NetSurf |
| PCRE2 10.47: `third_party/libgit2/deps/pcre2` | BSD-3-Clause: `LICENCE.md` | `src/user/lib/libgit2/pcre2` | git |
| llhttp 9.2.1: `third_party/libgit2/deps/llhttp` | MIT: `LICENSE-MIT` | through libgit2 | git |
| libpng 1.6.59: `third_party/libpng` (http://www.libpng.org) | PNG Reference Library License 2: `LICENSE` | `src/user/mk/png.mk` | `libpng.so`, NetSurf |
| libjpeg 9f: `third_party/libjpeg` (https://www.ijg.org) | IJG: `README`, "LEGAL ISSUES". Documentation must say: *this software is based in part on the work of the Independent JPEG Group* | `src/user/lib/jpeg` | `libjpeg.so`, NetSurf |
| libwebp 1.6.0: `third_party/libwebp` (https://chromium.googlesource.com/webm/libwebp) | BSD-3-Clause and a patent grant: `COPYING`, `PATENTS` | `src/user/mk/webp.mk` | `libwebp*.so`, `libsharpyuv.so`, NetSurf |
| stb_image 2.34, stb_truetype 1.28: `third_party/stb` (https://github.com/nothings/stb) | MIT **or** public domain: end of each file | `src/user/lib/image.c`, `src/user/lib/ttf.c` | `libimage.so`, `libgfx.so` |
| FreeType 2.15.0: `third_party/freetype` (https://freetype.org) | FreeType License **or** GPL-2.0: `LICENSE.TXT`. Documentation must credit the FreeType Project | `src/user/lib/freetype` | `libfreetype.so`, NetSurf |
| SDL 2.32.10: `third_party/SDL2` (https://libsdl.org) | zlib: `LICENSE.txt` | `src/user/lib/sdl2`, `src/sim/sdl`, `src/sim/screen`, `src/sim/sound` | `libSDL2.so`, the simulator |
| libogg 1.3.6, libvorbis 1.3.7: `third_party/libogg`, `third_party/libvorbis` (https://xiph.org) | BSD-3-Clause: `COPYING` | `src/user/lib/audiodec.c`, `src/user/lib/ogg` | `libogg.so`, `libvorbis*.so` |
| dr_mp3 0.7.4, dr_flac 0.13.4: `third_party/dr_libs` (https://github.com/mackron/dr_libs) | public domain (Unlicense) **or** MIT-0: end of each file | `src/user/lib/audiodec.c` | `libaudiodec.so` |
| TinySoundFont 0.9: `third_party/tsf` (https://github.com/schellingb/TinySoundFont) | MIT: top of `tsf.h` | `src/user/apps/doom/music.c` | the Doom pack |
| dav1d 1.5.5: `third_party/dav1d` (https://code.videolan.org/videolan/dav1d) | BSD-2-Clause: `COPYING`; patents: `doc/PATENTS` | `src/user/lib/dav1d` | `libdav1d.so` |
| libffi 3.8.3: `third_party/libffi` (https://github.com/libffi/libffi) | MIT: `LICENSE` | `src/user/lib/ffi` | `libffi.so` |
| FatFs R0.16: `third_party/fatfs` (http://elm-chan.org/fsw/ff/) | FatFs (BSD-style; the notice is needed in source copies only): `LICENSE.txt` | `src/user/lib/fatfs`, `src/user/programs/fatfs` | the `fatfs` server, `mkfs.fat` |
| The One True AWK 2025-12-25: `third_party/awk` (https://github.com/onetrueawk/awk) | Lucent (MIT-style): `LICENSE` | `src/user/apps/awk` | `/bin/awk` |
| OpenGL headers, Mesa 26.3.2: `third_party/glheaders/GL/gl.h`, `GL/glext.h`, `KHR/khrplatform.h` (https://gitlab.freedesktop.org/mesa/mesa) | MIT: top of each file | `src/user/lib/gl`: our own GL, no Mesa code | `libGL.so`, the devkit |
| GLU header, Mesa GLU 9.0.3: `third_party/glheaders/GL/glu.h` | SGI Free Software License B 2.0: top of the file | `src/user/lib/glu`: our own GLU | `libGLU.so`, the devkit |
| MinGW-w64's runtime: **not in the repository**, from the build machine | ZPL-2.1, MIT, BSD and public domain, by file | `mk/sim.mk` | the devkit's Windows simulator |
| NASM 3.02: `third_party/nasm` (https://www.nasm.us) | BSD-2-Clause: `LICENSE` | `src/user/mk/nasm.mk`: a build tool only | nothing on LeptOS |

NetSurf's libraries, all from the NetSurf 3.11 bundle, linked into NetSurf
(`src/user/mk/netsurf-libs.mk`): `libwapcaplet`, `libparserutils`,
`libhubbub`, `libdom`, `libcss`, `libnsutils`, `libnsgif`, `libnsbmp` and
`libnsfb` are **MIT** (`COPYING` in each). Two are more than that:

- `third_party/netsurf/libnspsl`: MIT, but `src/psl.inc` is made from
  Mozilla's public suffix list, **MPL-2.0**.
- `third_party/netsurf/libutf8proc`: MIT and the **Unicode data licence**
  (`LICENSE.md`).

## 3. Fonts, data, pictures and sound

| Source | Licence | Where it is used |
|---|---|---|
| DejaVu fonts 2.37: `third_party/dejavu` (https://dejavu-fonts.github.io) | Bitstream Vera licence; DejaVu's changes are public domain: `LICENSE`. A changed font may not keep the names "Bitstream" or "Vera" | `/usr/share/font`; `mk/assets.mk` also draws `DejaVuSansMono.rfn2` from it |
| Liberation fonts 2.1.5, Carlito, Caladea: `third_party/fonts` (https://github.com/liberationfonts/liberation-fonts, https://github.com/google/fonts, https://github.com/huertatipografica/Caladea) | SIL Open Font License 1.1: `liberation/LICENSE`, `carlito/OFL.txt`, `caladea/OFL.txt`. Unmodified, so they keep their reserved names ("Liberation", "Carlito", "Caladea" may not be used for a changed one) | the Documents pack (`docview`), Carlito and Liberation Sans also in the Spreadsheet pack (`sheet`), Liberation also in the Mail pack (`mail`), with their licences |
| Racing Sans One, by Pablo Impallari and Rodrigo Fuenzalida: `third_party/fonts/racingsansone/RacingSansOne-Regular.ttf` | SIL Open Font License 1.1: `src/packs/leptgp/OFL.txt`. Reserved name "Racing Sans" | the LeptOS GP pack, with its licence |
| Mozilla's root certificates: `third_party/cacert/cacert.pem` (https://curl.se/docs/caextract.html) | MPL-2.0 | `/etc/ssl/certs/ca-certificates.crt` |
| Hyphenation patterns, tex-hyphen: `third_party/hyph-utf8` (https://github.com/hyphenation/tex-hyphen) | English: Gerard D.C. Kuiken's own notice (free, notice kept). Hungarian: MPL-1.1, GPL-2.0 or LGPL-2.1, used under **MPL-1.1**. German: MIT. Texts: `README.md` there | the EPUB reader pack (`src/packs/epubreader/epubreader.lua`), `/usr/share/hyph` for `libtextlayout.so` |
| IANA tzdata 2026f (https://www.iana.org/time-zones) | public domain | `src/zoneinfo/zones.txt`, made by `tools/mkzones.sh` |
| libjpeg's and libpng's test pictures (`testorig.jpg`, `testprog.jpg`, `testimg.ppm`, `pngtest.png`) | as those libraries | the tests pack |

Made for LeptOS, with nobody else's licence: the 4x8 font
(`src/include/rat/font4x8.h`), the Retro theme's icons
(`tools/retroicons`), LeptOS GP's music (`tools/mkmusic`), the
screenshot sound (`tools/sounds/shutter.py`) and the achievement badges
(`tools/badges.py`).

**Not in the repository and not in an image:** Doom's game data (whoever
plays adds a WAD file of their own, `third_party/doom/README.md`), and any
artwork, font or music whose terms do not allow passing it on. The bought
design sheets in `docs/design` are only on the author's computer.

## 4. Our own code, with somebody else's as reference

Nothing here is marked as copied: the files say they took register
numbers, IDs and the order of steps from these sources. The licence is
that of the source consulted (looked up on 28 December 2026). It matters
if code was, or ever is, taken over as well.

| Our code | Reference | Licence of the reference |
|---|---|---|
| `src/include/rat/intel_gpu.h`, `src/user/programs/display/intel.c` | Linux's i915 driver (`drivers/gpu/drm/i915/display`, `include/drm/intel/pciids.h`) | MIT |
| `src/include/rat/svga.h`, `src/user/programs/display/svga.c` | VMware's `svga_reg.h` | GPL-2.0 or MIT |
| `src/include/rat/vmmdev.h`, `src/user/programs/vmmdevd/vmmdevd.c` | Linux's vboxguest (`vmmdev.h`, `vbox_vmmdev_types.h`), VirtualBox's `VMMDev.h` | GPL-2.0 or CDDL-1.0 (Linux's files) |
| `src/include/rat/nic_ids.h`, `src/user/programs/e1000d/e1000d.c` | Linux's e1000e (`hw.h`, `ich8lan.c`), Intel's documentation | **GPL-2.0** |
| `src/user/programs/rtl8168d/rtl8168d.c` | Linux's r8169, Realtek's datasheets | **GPL-2.0 only** |
| `src/user/programs/xhcid/xbox.c`, `pad.c` | Linux's pad drivers (xpad and others) and SDL's | **GPL-2.0-or-later** (xpad); zlib (SDL) |

Written from public specifications, with no source code named:
Multiboot2 (`src/kernel/multiboot2.h`), ext2 (`src/user/lib/ext2`,
`src/user/programs/ext2fs`), HID (`src/user/lib/hidparse.c`), Bech32
(`src/user/lib/bech32.c`), and SHA-256, HMAC, HKDF and scrypt
(`src/user/lib/sha256.c`, `src/user/lib/kdf.c`).

The configuration headers in `src/user/lib/<library>/` (`ffconf.h`,
`curl_config.h`, `jconfig.h`, the two `SDL_config.h`...) stand in for ones
the libraries' own build would make from their templates. Treat each as
under its library's licence.

## 5. The texts, for whoever gets LeptOS

The licence texts are on the image in `/usr/share/licenses`, one file for
each work, with a list in `README` there (`less
/usr/share/licenses/README`), and in the devkit's `licenses/`. The packs
carry those of the programs in them as well, since a pack can be passed on
alone: Doom, Links, NetSurf, ffplay, LeptOS GP, the EPUB reader, and the
fonts' in Documents, Spreadsheet and Mail.

`tools/mklicenses.sh` has the table and makes the files, out of the
libraries' own licence files, and out of `src/licenses` for the few that
are not in `third_party`. The build stops when a folder of `third_party` is
missing from the table or from this document, or a text is not found.

Two libraries come under a choice of licences, one of which is commonly
held not to fit GPL-2.0 programs. Links and NetSurf use Mbed TLS as
GPL-2.0-or-later (not Apache-2.0), and NetSurf uses FreeType as GPL-2.0
(not the FreeType License). The files say so.

## 6. Open points

Before LeptOS, the devkit or a pack is given to others:

1. **Source offer.** An image contains GPL and LGPL programs; their exact
   source has to be available to whoever gets it. The repository has it
   (tag the commit an image was built from), except for GRUB: the page
   with the download must have the address of its source, from section 1,
   beside the ISO, and the source must stay there as long as the ISO does.
2. **The network and pad drivers** in section 4 used GPL drivers as
   reference. If any code was taken over, not only facts, that file would
   have to be GPL-2.0 only, as Linux is, and carry its authors' notice.
3. **No notice in each file.** Our source files do not name the licence;
   `LICENSE` covers them. The GPL recommends a line in each.
