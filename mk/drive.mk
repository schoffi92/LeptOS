# mk/drive.mk - the disk images GRUB loads: the virtual drive (a RatFS
# image with everything LeptOS reads at run time) and the partitioned
# second disk.

DRIVE      := $(BUILD_DIR)/drive.img
DRIVE_SIZE ?= 67108864          # 64 MiB: the base system (the ported programs, FFmpeg and dav1d, headers), and room for /tmp; the packs are boot modules (mk/iso.mk)
# RatFS block size for the drive: 512, 2048 or 4096 bytes.
RATFS_BLOCK_SIZE ?= 4096

# Doom's game data is never shipped: a doom1.wad somebody keeps there for
# their own use stays out of the image.
DRIVE_FILES := $(filter-out src/drive/etc src/drive/kernel src/drive/home src/drive/var \
                 src/drive/doom1.wad,$(wildcard src/drive/*))
# The logged-in user's home and its Desktop folder (owned by jack, uid 1000),
# seeded with the .desktop launchers the desktop shows.
DESKTOP_SRC := $(wildcard src/drive/home/jack/Desktop/*)
DRIVE_DESKTOP_ARGS := $(foreach f,$(DESKTOP_SRC),home/jack/Desktop/$(notdir $(f)):0644:1000:100=$(f)) \
                      $(foreach f,$(DESKTOP_SRC),etc/skel/Desktop/$(notdir $(f)):0644=$(f))
# Shared desktop launchers under /usr/share/Desktop: shown on every user's
# desktop. The folder is root-owned and not world-writable (0755), so adding
# a launcher there needs root; the .desktop files are world-readable (0644).
SHARED_DESKTOP_SRC := $(wildcard src/share/Desktop/*)
DRIVE_SHARED_DESKTOP_ARGS := $(foreach f,$(SHARED_DESKTOP_SRC),usr/share/Desktop/$(notdir $(f)):0644=$(f))
# Users, groups and the OS description: readable by everyone, changed
# only by root.
DRIVE_ETC := src/drive/etc/passwd src/drive/etc/group src/drive/etc/os-release src/drive/etc/session src/drive/etc/login.conf src/drive/etc/fstab \
             src/drive/etc/timezone src/drive/etc/timesync src/drive/etc/network src/drive/etc/hostname src/drive/etc/firewall.conf src/drive/etc/virt.conf
DRIVE_DAEMONS := $(wildcard src/drive/etc/daemons/*.conf)
DRIVE_ETC_ARGS := $(foreach f,$(DRIVE_ETC),etc/$(notdir $(f)):0644=$(f)) \
                  $(foreach f,$(DRIVE_DAEMONS),etc/daemons/$(notdir $(f)):0644=$(f))
# The certificate authorities TLS trusts (Mozilla's list, via curl.se), where
# Unix programs look for them. lib/tls.c reads it.
CA_BUNDLE := third_party/cacert/cacert.pem
DRIVE_ETC_ARGS += etc/ssl/certs/ca-certificates.crt:0644=$(CA_BUNDLE)
# The keys pkg trusts: packs signed by one of them install (docs/signing.md).
# The build's own, which signs every pack it makes (mk/tools.mk).
DRIVE_ETC_ARGS += etc/pkg/keys/build.pub:0644=$(PACK_PUB)
# The keys lpatch trusts for system patches (docs/patching.md): the build's
# patch key (mk/tools.mk).
DRIVE_ETC_ARGS += etc/patch/keys/build.pub:0644=$(PATCH_PUB)
# The Software Center's first source: LeptOS's own apps and system updates,
# signed with the same two keys. It asks there only when the user says so.
# Without an address (make iso UPDATE_URL=) there is no source.
UPDATE_URL  ?= https://leptos.schoffi.hu/
UPDATE_CONF := $(if $(strip $(UPDATE_URL)),$(BUILD_DIR)/update-source.conf)
DRIVE_ETC_ARGS += $(if $(UPDATE_CONF),etc/software/:0755 etc/software/sources/:0755 \
                    etc/software/sources/leptos.conf:0644=$(UPDATE_CONF))
# Every build looks (the address is no file); written only when it changes.
$(BUILD_DIR)/update-source.conf: $(PACK_PUB) $(PATCH_PUB) FORCE
	@new=$$(printf 'name = leptos\ntitle = LeptOS\nurl = %s\ntype = packs\non = yes\napp_key = %s\nsystem_key = %s' \
	    '$(strip $(UPDATE_URL))' "$$(sed -n 2p $(PACK_PUB))" "$$(sed -n 2p $(PATCH_PUB))"); \
	[ "$$new" = "$$(cat $@ 2>/dev/null)" ] || printf '%s\n' "$$new" > $@

# The programs on the drive: DRIVE_PROGRAMS in /bin and
# DRIVE_SYSTEM_PROGRAMS in /sbin (services run as root), stripped of debug
# info. Apps that stand alone (clock, paint, monitor, sysmon, play) and the
# test programs are packs instead (src/packs/), so a user can remove them.
# hello stays: launch loads it from the drive at boot, before any pack is
# mounted.
DRIVE_PROGRAMS := hello id sh sudo lua \
                  edit logview desktop filer trash props clipd filedlg \
                  appman settings timezone timesync timeset netcfg netset passwd useradd userdel usermod userset disks diskset hwreportdlg \
                  msgbox inputbox formdlg fontbake tray notifyd notify pimd printd lp printset games volumemixerdlg patchbay padset soundctl record runas terminal appearance inputset displayset deskedit kill installer sysupdate daemon svcset fw fwset \
                  ls cat echo mkdir rmdir mkfifo touch cpio mv cp rm chmod chown ln mount umount mkfs.ext2 mkfs.ratfs mkfs.fat mkiso burn pkg applaunch open \
                  grep sed sort uniq wc head tail cut tr tee xargs nl seq printf \
                  find diff patch install awk less cmp sha256sum tar gzip bzip2 xz zip unzip ps df du date uname hostname poweroff env whoami sleep clip \
                  basename dirname which stat true false clear screenshot wndls fsinfo glinfo \
                  ping ifconfig wget curl traceroute netstat arp pads nslookup telnet nc git devkit tcc leptos-cc ar strip pkg-config mkpack minisign age age-keygen ssh-keygen ffmpeg ffprobe
DRIVE_SYSTEM_PROGRAMS := svcd sudod powerd virtd crashsave hwreport greeter fs packfs regd audiod audnull netd diskpart usbstor satacd isofs imgdev ext2fs fatfs leptinstall lpatch sysupgrade syspatcher
DRIVE_PROGRAM_FILES := $(addprefix $(DP)/,$(DRIVE_PROGRAMS) $(DRIVE_SYSTEM_PROGRAMS) ratfsck ext2fsck)
# Programs: owned by root, everyone may run them (0755). /tmp: everyone
# may create files there, only the owner may delete them (sticky, 1777).
# /kernel/launch.list: what init starts after booting (0644: only root may
# change it, or init refuses it). /apps: where regd mounts the packs; the
# directory is there so the path resolves (realpath checks each prefix).
# The checkers are the programs ratfsck (also a boot module) and ext2fsck,
# installed under the names fsck tools have: /sbin/fsck.ratfs, fsck.ext2.
# gzip is also gunzip and zcat (it looks at the name it was run by), and
# bzip2 and xz have such names too; reboot is poweroff. ar is also ranlib, and leptos-cc is cc,
# the name make runs when a makefile names no compiler.
DRIVE_PROGRAM_ARGS := $(foreach p,$(DRIVE_PROGRAMS),bin/$(p):0755=$(DP)/$(p)) \
                      $(foreach p,$(DRIVE_SYSTEM_PROGRAMS),sbin/$(p):0755=$(DP)/$(p)) \
                      sbin/fsck.ratfs:0755=$(DP)/ratfsck sbin/fsck.ext2:0755=$(DP)/ext2fsck \
                      bin/gunzip:0755=$(DP)/gzip bin/zcat:0755=$(DP)/gzip \
                      bin/bunzip2:0755=$(DP)/bzip2 bin/bzcat:0755=$(DP)/bzip2 \
                      bin/unxz:0755=$(DP)/xz bin/xzcat:0755=$(DP)/xz \
                      bin/reboot:0755=$(DP)/poweroff \
                      bin/ranlib:0755=$(DP)/ar bin/cc:0755=$(DP)/leptos-cc
DRIVE_DIR_ARGS := tmp/:1777 kernel/:0755 trash/:1777 etc/daemons/:0755 etc/ssl/:0755 etc/ssl/certs/:0755 etc/pkg/:0755 etc/pkg/keys/:0755 etc/patch/:0755 etc/patch/keys/:0755 etc/skel/:0755 etc/skel/Desktop/:0755 apps/:0755 \
                  home/:0755 home/jack/:0755:1000:100 home/jack/Desktop/:0755:1000:100 \
                  home/jack/.config/:0755:1000:100 \
                  usr/:0755 usr/share/:0755 usr/share/Desktop/:0755 usr/share/forms/:0755 usr/share/sounds/:0755 \
                  usr/share/system/:0755 usr/share/system/lang/:0755 usr/share/zoneinfo/:0755 var/:0755 var/lib/:0755 var/lib/timesync/:0755
DRIVE_LIST := src/drive/kernel/launch.list

# Shared libraries, in /lib: the one place the dynamic loader looks
# (root-owned: see docs/shared_libraries.md). Stripped like the programs.
# The versioned ones (mk/libversions.mk) go in as their release, with the
# soname, which programs ask for, and the plain name as links:
#
#   lib/libz.so.1.4.0   lib/libz.so.1 -> libz.so.1.4.0   lib/libz.so -> libz.so.1
#
# The loader's test libraries (libdyn*) have plain names only.
include mk/libversions.mk
DRIVE_TEST_LIBS := libdyn0.so libdyn1.so libdyn2.so libdyn3.so
DRIVE_LIB_FILES := $(foreach x,$(SHLIB_NAMES),$(DP)/lib$(x).so) $(addprefix $(DP)/,$(DRIVE_TEST_LIBS))
DRIVE_LIB_ARGS := lib/:0755 \
    $(foreach x,$(SHLIB_NAMES),lib/$(call shlib_file,$(x)):0755=$(DP)/lib$(x).so \
                               lib/$(call shlib_soname,$(x))@$(call shlib_file,$(x)) \
                               lib/lib$(x).so@$(call shlib_soname,$(x))) \
    $(foreach l,$(DRIVE_TEST_LIBS),lib/$(l):0755=$(DP)/$(l))
$(DP)/%.so: $(BUILD_DIR)/user/%.so
	@mkdir -p $(dir $@)
	strip -o $@ $<

# What /bin/tcc compiles with (src/user/lib/tcc/config.h): the headers and
# start files of a C development system, gathered in a tree of their own
# ($(DEVROOT)) and added to the drive file by file, as they are:
#
#   usr/include          newlib's headers; LeptOS's own (gfx.h, image.h,
#                        audiodec.h, audio.h, rat/); and those of the shared
#                        libraries with small headers (zlib, Lua, cJSON, WebP,
#                        libffi, Monocypher)
#   usr/include/SDL2     SDL 2's headers, with our SDL_config.h (src/user/mk/sdl2.mk)
#   usr/include/GL, KHR  OpenGL: gl.h, glext.h, glu.h (third_party/glheaders) and
#                        our lept.h (contexts on gfx windows); khrplatform.h
#   usr/include/libav*, libsw*
#                        FFmpeg's, as its make install-headers gives them
#                        (tools/build-ffmpeg.sh stages them)
#   usr/include/dav1d    dav1d's (third_party/dav1d/include/dav1d)
#   usr/include/leptos   our POSIX headers (posix/include), searched before
#                        newlib's, which some of them wrap (#include_next)
#   usr/include/lept     the rest of libc.so's and libgfx.so's own API, and
#                        libtls.so's: <lept/fs.h>, <lept/utf8.h>, <lept/tls.h>,
#                        ... (in a folder of their own: names such as utf8.h
#                        and tls.h are common in other projects)
#   usr/include/openssl  the OpenSSL API subset in libtls.so (lib/ossl)
#   usr/include/curl, ogg, vorbis, freetype2, webp/sharpyuv; png.h,
#   jpeglib.h, libtcc.h  the other shared libraries' public headers, with
#                        the configuration headers their builds use
#                        (pnglibconf.h, jconfig.h, ogg/config_types.h)
#   usr/lib/crt1.o       a program's start code (crt0_dyn), crti.o, crtn.o
#   usr/lib/tcc/         TinyCC's own headers, libtcc1.a and runmain.o (tcc -run)
#   usr/lib/pkgconfig/   the libraries' .pc files (tools/mkpc.sh), for pkg-config
#
# The libraries to link against are the ones in /lib.
DEVROOT        := $(BUILD_DIR)/devroot
DEV_UAPP       := $(BUILD_DIR)/user/app
DEV_FFI_H      := $(DEV_UAPP)/lib/ffi/include/ffi.h $(DEV_UAPP)/lib/ffi/include/ffitarget.h
DEV_BUILT      := $(DEV_UAPP)/posix/crt0_dyn.asm.o $(DEV_UAPP)/lib/tcc/libtcc1.a $(DEV_UAPP)/lib/tcc/runmain.o \
                  $(DEV_UAPP)/lib/tcc/crti.o $(DEV_UAPP)/lib/tcc/crtn.o $(DEV_FFI_H) \
                  $(DEV_UAPP)/lib/sdl2/include/SDL2/.stamp $(BUILD_DIR)/user/ffmpeg/built.stamp \
                  $(DEV_UAPP)/lib/png/include/pnglibconf.h
$(DEV_BUILT): user ;
DEV_LEPTOS_H   := $(addprefix src/user/lib/,gfx.h image.h audiodec.h audio.h libintl.h mgf/mgf.h lept2d/lept2d.h textlayout/textlayout.h pdfout/pdfout.h office/doc.h office/officefile.h sheet/sheet.h mail/mail.h pim/pim.h print/print.h game/lgame.h daemon/ldaemon.h sound/lsound.h)
DEV_LIB_H      := third_party/zlib/zlib.h third_party/zlib/zconf.h \
                  $(addprefix third_party/lua/,lua.h luaconf.h lualib.h lauxlib.h) third_party/cJSON/cJSON.h \
                  third_party/expat/lib/expat.h third_party/expat/lib/expat_external.h \
                  third_party/monocypher/src/monocypher.h third_party/monocypher/src/optional/monocypher-ed25519.h
DEV_WEBP_H     := $(addprefix third_party/libwebp/src/webp/,decode.h encode.h types.h demux.h mux.h mux_types.h)
DEV_GL_H       := $(addprefix third_party/glheaders/GL/,gl.h glext.h glu.h) src/user/lib/gl/GL/lept.h
DEV_KHR_H      := third_party/glheaders/KHR/khrplatform.h
DEV_FF_H       := $(BUILD_DIR)/user/ffmpeg/staged/usr/include
DEV_DAV1D_H    := $(addprefix third_party/dav1d/include/dav1d/,common.h data.h dav1d.h headers.h picture.h version.h)
# libc.so's, libgfx.so's and libtls.so's own, beyond the five above: in lept/.
DEV_LEPT_H     := $(addprefix src/user/lib/,fs.h pty_client.h userdir.h tz.h netconf.h rootrun.h \
                    textfield.h clip.h theme.h uitheme.h uifont.h xml.h uiform.h ttf.h utf8.h inputcfg.h \
                    padcfg.h displaycfg.h termline.h tls.h httpc.h keepfile.h)
DEV_OSSL_H     := $(wildcard src/user/lib/ossl/include/openssl/*.h)
DEV_CURL_H     := $(wildcard third_party/curl/include/curl/*.h)
DEV_PNG_H      := third_party/libpng/png.h third_party/libpng/pngconf.h
DEV_JPEG_H     := $(addprefix third_party/libjpeg/,jpeglib.h jmorecfg.h jerror.h) src/user/lib/jpeg/jconfig.h
DEV_OGG_H      := third_party/libogg/include/ogg/ogg.h third_party/libogg/include/ogg/os_types.h \
                  src/user/lib/ogg/ogg/config_types.h
DEV_VORBIS_H   := $(wildcard third_party/libvorbis/include/vorbis/*.h)
DEV_SHARPYUV_H := third_party/libwebp/sharpyuv/sharpyuv.h third_party/libwebp/sharpyuv/sharpyuv_csp.h
DEV_FT_DIR     := third_party/freetype/include
DEV_SOURCES    := $(wildcard src/user/posix/include/*.h src/user/posix/include/*/*.h src/include/rat/*.h \
                    third_party/tinycc/include/*.h) $(DEV_LEPTOS_H) $(DEV_LIB_H) $(DEV_WEBP_H) \
                  $(DEV_GL_H) $(DEV_KHR_H) $(DEV_DAV1D_H) $(DEV_LEPT_H) $(DEV_OSSL_H) $(DEV_CURL_H) \
                  $(DEV_PNG_H) $(DEV_JPEG_H) $(DEV_OGG_H) $(DEV_VORBIS_H) $(DEV_SHARPYUV_H) \
                  third_party/tinycc/libtcc.h $(wildcard src/user/lib/freetype/*.h) $(shell find $(DEV_FT_DIR) -name '*.h' -not -path '*/internal/*')
$(DEVROOT)/.stamp: $(DEV_SOURCES) $(DEV_BUILT) $(NEWLIB) tools/mkpc.sh tools/devheaders.sh mk/drive.mk
	rm -rf $(DEVROOT)
	mkdir -p $(DEVROOT)/usr/include/leptos $(DEVROOT)/usr/include/rat $(DEVROOT)/usr/include/webp \
	    $(DEVROOT)/usr/lib/tcc/include $(DEVROOT)/usr/include/SDL2 $(DEVROOT)/usr/include/GL \
	    $(DEVROOT)/usr/include/KHR $(DEVROOT)/usr/include/dav1d
	cp -r $(SYSROOT)/x86_64-elf/include/. $(DEVROOT)/usr/include/
	# newlib's that do not work here: C11 threads (thrd_*: libc.so has
	# pthreads, not these), utmp and MIPS registers (headers of other systems).
	rm -f $(addprefix $(DEVROOT)/usr/include/,threads.h utmp.h regdef.h)
	cp -r src/user/posix/include/. $(DEVROOT)/usr/include/leptos/
	cp src/include/rat/*.h $(DEVROOT)/usr/include/rat/
	cp $(DEV_LEPTOS_H) $(DEV_LIB_H) $(DEVROOT)/usr/include/
	cp $(DEV_WEBP_H) $(DEVROOT)/usr/include/webp/
	cp $(DEV_FFI_H) $(DEVROOT)/usr/include/
	cp $(DEV_UAPP)/lib/sdl2/include/SDL2/*.h $(DEVROOT)/usr/include/SDL2/
	cp $(DEV_GL_H) $(DEVROOT)/usr/include/GL/
	cp $(DEV_KHR_H) $(DEVROOT)/usr/include/KHR/
	cp -r $(DEV_FF_H)/. $(DEVROOT)/usr/include/
	cp $(DEV_DAV1D_H) $(DEVROOT)/usr/include/dav1d/
	mkdir -p $(addprefix $(DEVROOT)/usr/include/,lept openssl curl ogg vorbis webp/sharpyuv freetype2)
	cp $(DEV_LEPT_H) $(DEVROOT)/usr/include/lept/
	cp $(DEV_OSSL_H) $(DEVROOT)/usr/include/openssl/
	cp $(DEV_CURL_H) $(DEVROOT)/usr/include/curl/
	cp $(DEV_PNG_H) $(DEV_UAPP)/lib/png/include/pnglibconf.h $(DEV_JPEG_H) third_party/tinycc/libtcc.h \
	    $(DEVROOT)/usr/include/
	cp $(DEV_OGG_H) $(DEVROOT)/usr/include/ogg/
	cp $(DEV_VORBIS_H) $(DEVROOT)/usr/include/vorbis/
	cp $(DEV_SHARPYUV_H) $(DEVROOT)/usr/include/webp/sharpyuv/
	cp src/user/lib/freetype/ft2build.h src/user/lib/freetype/leptos_ftoption.h \
	    src/user/lib/freetype/leptos_ftmodule.h $(DEVROOT)/usr/include/freetype2/
	cd $(DEV_FT_DIR) && find freetype -name '*.h' -not -path '*/internal/*' \
	    -exec install -D -m 644 {} $(abspath $(DEVROOT))/usr/include/freetype2/{} \;
	cp third_party/tinycc/include/*.h $(DEVROOT)/usr/lib/tcc/include/
	cp $(DEV_UAPP)/lib/tcc/libtcc1.a $(DEV_UAPP)/lib/tcc/runmain.o $(DEVROOT)/usr/lib/tcc/
	cp $(DEV_UAPP)/posix/crt0_dyn.asm.o $(DEVROOT)/usr/lib/crt1.o
	cp $(DEV_UAPP)/lib/tcc/crti.o $(DEV_UAPP)/lib/tcc/crtn.o $(DEVROOT)/usr/lib/
	sh tools/devheaders.sh $(DEVROOT)/usr/include
	sh tools/mkpc.sh --system $(DEVROOT)
	touch $@
# Its files, as mkratfs arguments (path:0644=host path), listed when the
# drive is made.
DRIVE_DEV_ARGS = $$(cd $(DEVROOT) && find usr -type f -printf '%p:0644=$(DEVROOT)/%p\n')

# A program as the drive (and a pack) carries it: without debug info.
$(DP)/%: $(BUILD_DIR)/user/%.elf
	@mkdir -p $(dir $@)
	strip -o $@ $(BUILD_DIR)/user/$*.elf

# The packs (src/packs/*/pack.mk): the pre-installed ones are not on the
# drive but boot modules (mk/iso.mk), which the registry names as
# /proc/boot/<name>.lapp; regd reads the registry at boot to bring each
# pack up (pkg edits it via regd, and puts packs it installs in
# /var/lib/pkg). Loose ones ship at the root, uninstalled, so `pkg install`
# can place them.
DRIVE_PACK_ARGS := var/lib/pkg/registry:0644=src/drive/var/lib/pkg/registry \
                   $(foreach p,$(LOOSE_PACKS),$(notdir $(p)):0644=$(p))

.PHONY: packs
packs: $(PACKS) $(LOOSE_PACKS)

# /etc/shadow: password hashes, readable by root only (0600), each with a
# new random salt. Rebuilt when a password changes: shadow.input holds a
# hash of the passwords and is rewritten only when that hash differs, so an
# unchanged build keeps the drive image as it is. jack and daisy get passwords
# (JACK_PASSWORD / DAISY_PASSWORD, make JACK_PASSWORD=... to choose another);
# root and guest have none ("!": locked).
JACK_PASSWORD  ?= jack
DAISY_PASSWORD ?= daisy
SHADOW := $(BUILD_DIR)/etc/shadow

.PHONY: FORCE
SHADOW_INPUT := $(BUILD_DIR)/etc/shadow.input
$(SHADOW_INPUT): FORCE
	@mkdir -p $(dir $@)
	@echo 'jack:$(JACK_PASSWORD) daisy:$(DAISY_PASSWORD)' | sha256sum | cmp -s - $@ || \
	    { echo 'jack:$(JACK_PASSWORD) daisy:$(DAISY_PASSWORD)' | sha256sum > $@; }

$(SHADOW): $(MKSHADOW) $(SHADOW_INPUT)
	@mkdir -p $(dir $@)
	@$(MKSHADOW) $@ 'root:!' 'jack:$(JACK_PASSWORD)' 'guest:!' 'daisy:$(DAISY_PASSWORD)'

# Everything on the drive, as mkratfs items. make release (mk/patch.mk)
# lists the same items, so a release is exactly what the drive holds.
# (bin/scpt: the DevKit's Software Center's command, or word that it is missing.)
DRIVE_SCRIPT_ARGS := bin/scpt:0755=src/user/scripts/scpt
DRIVE_ITEMS = $(DRIVE_DIR_ARGS) $(DRIVE_FILES) $(DRIVE_ETC_ARGS) \
    etc/shadow:0600=$(SHADOW) kernel/launch.list:0644=$(DRIVE_LIST) $(DRIVE_PROGRAM_ARGS) \
    $(DRIVE_DESKTOP_ARGS) $(DRIVE_SHARED_DESKTOP_ARGS) $(DRIVE_FONT_ARGS) $(DRIVE_FORM_ARGS) $(DRIVE_LANG_ARGS) \
    $(DRIVE_ZONE_ARGS) $(DRIVE_HYPH_ARGS) $(DRIVE_SOUND_ARGS) $(DRIVE_ICON_ARGS) $(DRIVE_THEME_ARGS) $(DRIVE_PACK_ARGS) $(DRIVE_LIB_ARGS) \
    $(DRIVE_DEV_ARGS) $(DRIVE_GRUB_ARGS) $(DRIVE_LOCALE_ARGS) $(DRIVE_LICENSE_ARGS) $(DRIVE_SCRIPT_ARGS) $(DRIVE_FILELIST_ARG)

# The list of all that, on the drive too: the System Patcher compares an
# installed system with its own list and a newer one's (docs/upgrading.md).
DRIVE_FILELIST     := $(BUILD_DIR)/files.txt
DRIVE_FILELIST_ARG := usr/share/system/files.txt:0644=$(DRIVE_FILELIST)
drive_empty :=
drive_space := $(drive_empty) $(drive_empty)
define drive_newline


endef

$(DRIVE): $(MKRATFS) $(RATFSCK) $(SOUND_SRC) $(DRIVE_FILES) $(DESKTOP_SRC) $(SHARED_DESKTOP_SRC) $(DRIVE_ETC) $(DRIVE_DAEMONS) $(CA_BUNDLE) src/user/scripts/scpt $(PACK_PUB) $(PATCH_PUB) $(UPDATE_CONF) \
          $(DRIVE_LIST) $(SHADOW) $(DRIVE_PROGRAM_FILES) $(FORM_SRC) $(LANG_SRC) $(ZONE_SRC) $(HYPH_SRC) $(FONTS) $(TTF_FILES) $(ICONS) $(THEMES) \
          $(LOOSE_PACKS) src/drive/var/lib/pkg/registry $(DRIVE_LIB_FILES) mk/libversions.mk $(DEVROOT)/.stamp tools/mkpatch/filelist.py tools/mkpatch/mkpatch.py \
          $(GRUB_BOOT_IMG) $(GRUB_CORE_IMG) $(GRUB_EFI_IMG) $(LOCALE_MO) $(LICENSE_STAMP)
	@mkdir -p $(dir $@)
	$(file > $(DRIVE_FILELIST).items,$(subst $(drive_space),$(drive_newline),$(strip $(filter-out $(DRIVE_DEV_ARGS) $(DRIVE_FILELIST_ARG),$(DRIVE_ITEMS)))))
	(cd $(DEVROOT) && find usr -type f -printf '%p:0644=$(DEVROOT)/%p\n') >> $(DRIVE_FILELIST).items
	python3 tools/mkpatch/filelist.py $(DRIVE_FILELIST).items $(LOCALE_VERSION) $(DRIVE_FILELIST)
	SOURCE_DATE_EPOCH='$(SOURCE_DATE_EPOCH)' $(MKRATFS) -b $(RATFS_BLOCK_SIZE) -j $@ $(DRIVE_SIZE) $(DRIVE_ITEMS)
	$(RATFSCK) -fn $@ || { rm -f $@; exit 1; }

# A second RatFS, on its own partition: a small image with a marker file,
# wrapped in an MBR so partd can find and serve it as the "part1" device.
PART_LABEL := $(BUILD_DIR)/part1-label.txt
PART1_IMG  := $(BUILD_DIR)/part1.img
PARTS      := $(BUILD_DIR)/parts.img

$(PART_LABEL):
	@mkdir -p $(dir $@)
	@printf 'a second RatFS, living in partition 1\n' > $@

$(PART1_IMG): $(MKRATFS) $(RATFSCK) $(PART_LABEL)
	@mkdir -p $(dir $@)
	SOURCE_DATE_EPOCH='$(SOURCE_DATE_EPOCH)' $(MKRATFS) -b $(RATFS_BLOCK_SIZE) $@ 1048576 label.txt:0644=$(PART_LABEL)
	$(RATFSCK) -fn $@ || { rm -f $@; exit 1; }

# An ext2 volume on partition 2 (type 83), made by mkext2 with the
# formatter LeptOS uses, for ext2test: a label, small files, one big enough
# for double-indirect blocks (1 KiB blocks: past 268 KiB), a directory, a
# file owned by jack, a long name and a symbolic link.
PART2_IMG      := $(BUILD_DIR)/part2.img
EXT2_TEST_DIR  := $(BUILD_DIR)/ext2test-files
EXT2_LONG_NAME := a-name-of-two-hundred-bytes-$(shell printf '%0172d' 0)
$(PART2_IMG): $(MKEXT2) $(EXT2FSCK)
	@mkdir -p $(EXT2_TEST_DIR)
	@printf 'hello from an ext2 volume\n' > $(EXT2_TEST_DIR)/hello.txt
	@printf 'only jack may read this\n' > $(EXT2_TEST_DIR)/jack.txt
	@seq 1 60000 > $(EXT2_TEST_DIR)/numbers.txt
	$(MKEXT2) -b 1024 -L ext2test $@ 2M \
	    hello.txt=$(EXT2_TEST_DIR)/hello.txt \
	    numbers.txt=$(EXT2_TEST_DIR)/numbers.txt \
	    docs/jack.txt:0600:1000:100=$(EXT2_TEST_DIR)/jack.txt \
	    docs/$(EXT2_LONG_NAME)=$(EXT2_TEST_DIR)/hello.txt \
	    docs/hello-link@../hello.txt \
	    tmp/:1777
	$(EXT2FSCK) -fn $@ || { rm -f $@; exit 1; }

# Partition 3: 1 MiB of zeros, which /bin/mkfs.ext2 formats at every boot
# (launch.list) and ext2fs then serves at /mnt/fresh.
PART3_IMG := $(BUILD_DIR)/part3.img
$(PART3_IMG):
	@mkdir -p $(dir $@)
	@head -c 1048576 /dev/zero > $@

# Partition 4: 4 MiB of zeros for fscktest, which makes RatFS volumes on
# it, damages them and has fsck.ratfs repair them.
PART4_IMG := $(BUILD_DIR)/part4.img
$(PART4_IMG):
	@mkdir -p $(dir $@)
	@head -c 4194304 /dev/zero > $@

$(PARTS): $(MKPART) $(PART1_IMG) $(PART2_IMG) $(PART3_IMG) $(PART4_IMG)
	@mkdir -p $(dir $@)
	$(MKPART) $@ $(PART1_IMG) $(PART2_IMG):83 $(PART3_IMG):83 $(PART4_IMG)
