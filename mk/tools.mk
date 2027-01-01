# mk/tools.mk - the build tools: programs that run on this machine, not on
# LeptOS, and make the images, packs, fonts, icons and themes.

# The time files have in the images: the last commit's, so the same source
# makes the same image (no git: none). Set it to build with another.
ifndef SOURCE_DATE_EPOCH
# (Without git, as in a downloaded archive: the sources' own date.)
SOURCE_DATE_EPOCH := $(or $(shell git log -1 --format=%ct 2>/dev/null),$(shell stat -c %Y Makefile))
endif

# mkratfs: creates RatFS images, with the code LeptOS formats with
# (src/user/lib/ratfs/; docs/ratfs_spec.md).
RATFS_LIB_SRC := src/user/lib/ratfs/ratfs_rd.c src/user/lib/ratfs/ratfs_fmt.c
RATFS_LIB_DEPS := $(RATFS_LIB_SRC) src/user/lib/ratfs/ratfs_lib.h src/include/rat/ratfs.h
MKRATFS := $(BUILD_DIR)/tools/mkratfs
$(MKRATFS): tools/mkratfs/mkratfs.c $(RATFS_LIB_DEPS)
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Isrc/include -Isrc/user/lib/ratfs -o $@ $< $(RATFS_LIB_SRC)

# ratfsck: checks (and repairs) a RatFS image with the checker LeptOS's
# fsck.ratfs uses (src/user/lib/ratfs/ratfsck.c). The build runs it on every
# RatFS image it makes (mk/drive.mk).
RATFSCK := $(BUILD_DIR)/tools/ratfsck
$(RATFSCK): tools/ratfsck/ratfsck.c src/user/lib/ratfs/ratfsck.c $(RATFS_LIB_DEPS)
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Isrc/include -Isrc/user/lib/ratfs -o $@ $< \
	    $(RATFS_LIB_SRC) src/user/lib/ratfs/ratfsck.c

# mkext2: creates ext2 images, with the formatter LeptOS uses
# (src/user/lib/ext2/ext2fmt.c; docs/ext2.md).
MKEXT2 := $(BUILD_DIR)/tools/mkext2
$(MKEXT2): tools/mkext2/mkext2.c src/user/lib/ext2/ext2fmt.c src/user/lib/ext2/ext2fmt.h src/user/lib/ext2/ext2.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Isrc/user/lib/ext2 -o $@ tools/mkext2/mkext2.c src/user/lib/ext2/ext2fmt.c

# ext2fsck: checks (and repairs) an ext2 image with the checker LeptOS's
# fsck.ext2 uses (src/user/lib/ext2/ext2fsck.c). The build runs it on the
# ext2 image it makes (mk/drive.mk).
EXT2FSCK := $(BUILD_DIR)/tools/ext2fsck
$(EXT2FSCK): tools/ext2fsck/ext2fsck.c src/user/lib/ext2/ext2fsck.c src/user/lib/ext2/ext2fsck.h src/user/lib/ext2/ext2.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Isrc/user/lib/ext2 -o $@ tools/ext2fsck/ext2fsck.c src/user/lib/ext2/ext2fsck.c

# mkpart: wraps filesystem images into an MBR- or GPT-partitioned disk
# image, with the partition-table code LeptOS uses (lib/parttable).
PARTTABLE_SRC := src/user/lib/parttable/parttable.c src/user/lib/parttable/parttable.h
MKPART := $(BUILD_DIR)/tools/mkpart
$(MKPART): tools/mkpart/mkpart.c $(PARTTABLE_SRC)
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Isrc/user/lib/parttable -o $@ tools/mkpart/mkpart.c src/user/lib/parttable/parttable.c

# mkfat32: a FAT32 image holding some files (the EFI System Partition),
# with the formatter the installer uses (lib/fat32).
MKFAT32 := $(BUILD_DIR)/tools/mkfat32
$(MKFAT32): tools/mkfat32/mkfat32.c src/user/lib/fat32/fat32.c src/user/lib/fat32/fat32.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Isrc/user/lib/fat32 -o $@ tools/mkfat32/mkfat32.c src/user/lib/fat32/fat32.c

# The signing code mkpack and packkey share with LeptOS: lib/minisig.c
# (minisign's formats) on Monocypher, built for this machine.
HOST_SIGN_SRC := src/user/lib/minisig.c src/user/lib/kdf.c src/user/lib/base64.c src/user/lib/sha256.c \
                 third_party/monocypher/src/monocypher.c third_party/monocypher/src/optional/monocypher-ed25519.c
HOST_SIGN_CFLAGS := -Isrc/user/lib -Ithird_party/monocypher/src -Ithird_party/monocypher/src/optional

# The key the build signs packs with: a minisign key, made by packkey the
# first time, outside the repository (never commit a secret key). Each
# build machine has its own; its public key goes on the drive as
# /etc/pkg/keys/build.pub (mk/drive.mk). docs/signing.md.
PACK_KEY ?= $(HOME)/.config/leptos/pack.key
export PACK_KEY
PACK_PUB := $(BUILD_DIR)/pack-key.pub
PACKKEY  := $(BUILD_DIR)/tools/packkey
$(PACKKEY): tools/mkpack/packkey.c $(HOST_SIGN_SRC) src/user/lib/minisig.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra $(HOST_SIGN_CFLAGS) -o $@ tools/mkpack/packkey.c $(HOST_SIGN_SRC)
# Run every build (the key may have been replaced); packkey rewrites the
# public key only when it changes, so nothing is rebuilt otherwise.
$(PACK_PUB): $(PACKKEY) FORCE
	$(PACKKEY) $(PACK_KEY) $@

# The key system patches are signed with: another minisign key, made the
# same way the first time, never committed. Its public key goes on the
# drive as /etc/patch/keys/build.pub, which lpatch trusts. Separate from
# the pack key, so a pack signer cannot sign system patches
# (docs/patching.md).
PATCH_KEY ?= $(HOME)/.config/leptos/patch.key
PATCH_PUB := $(BUILD_DIR)/patch-key.pub
$(PATCH_PUB): $(PACKKEY) FORCE
	$(PACKKEY) $(PATCH_KEY) $@ patch

# patchsign: signs a patch's SHA256SUMS (and checks a signature), for
# tools/mkpatch/mkpatch.py (mk/patch.mk).
PATCHSIGN := $(BUILD_DIR)/tools/patchsign
$(PATCHSIGN): tools/mkpatch/patchsign.c $(HOST_SIGN_SRC) src/user/lib/minisig.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra $(HOST_SIGN_CFLAGS) -o $@ tools/mkpatch/patchsign.c $(HOST_SIGN_SRC)

# mkpack: bundles an app's manifest and files into a .lapp pack (a stored
# zip), signed with PACK_KEY. It depends on the public key, so a new key
# rebuilds (re-signs) every pack. Lua (third_party/lua, built once into
# host objects) compiles a Lua pack's scripts at pack time.
MKPACK := $(BUILD_DIR)/tools/mkpack
# The libraries in /lib, by soname (mk/libversions.mk, included later: used
# only in the recipe), and the loader's test libraries: what mkpack accepts
# as a system library a pack's program needs.
MKPACK_SYSLIBS = $(foreach x,$(SHLIB_NAMES),$(call shlib_soname,$(x))) $(DRIVE_TEST_LIBS)
HOST_LUA_SRC := $(filter-out third_party/lua/lua.c third_party/lua/luac.c third_party/lua/onelua.c,\
                $(wildcard third_party/lua/*.c))
HOST_LUA_OBJ := $(HOST_LUA_SRC:third_party/lua/%.c=$(BUILD_DIR)/tools/hostlua/%.o)
$(BUILD_DIR)/tools/hostlua/%.o: third_party/lua/%.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -DLUA_USE_POSIX -c -o $@ $<
$(MKPACK): tools/mkpack/mkpack.c src/user/lib/sha256.c src/user/lib/sha256.h \
           third_party/cJSON/cJSON.c third_party/cJSON/cJSON.h \
           src/user/lib/xml.c src/user/lib/xml.h src/user/lib/uiform.c src/user/lib/uiform.h \
           $(HOST_SIGN_SRC) src/user/lib/minisig.h $(PACK_PUB) $(HOST_LUA_OBJ) mk/libversions.mk
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra $(HOST_SIGN_CFLAGS) -Ithird_party/cJSON -Ithird_party/lua -o $@ \
	    -DMKPACK_SYSLIBS='"$(MKPACK_SYSLIBS)"' \
	    tools/mkpack/mkpack.c third_party/cJSON/cJSON.c \
	    src/user/lib/xml.c src/user/lib/uiform.c $(HOST_SIGN_SRC) $(HOST_LUA_OBJ) -lm

# mkshadow: writes /etc/shadow, salted password hashes.
MKSHADOW := $(BUILD_DIR)/tools/mkshadow
$(MKSHADOW): tools/mkshadow/mkshadow.c src/user/lib/sha256.c src/user/lib/sha256.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Isrc/user/lib -o $@ tools/mkshadow/mkshadow.c \
	    src/user/lib/sha256.c

# mkfont: writes font4x8 out as .rfn files.
MKFONT := $(BUILD_DIR)/tools/mkfont
$(MKFONT): tools/mkfont/mkfont.c src/include/rat/font4x8.h src/include/rat/rfn.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Isrc/include -o $@ $<

# mkttf: bakes a TrueType face to a grayscale RFN2.
MKTTF := $(BUILD_DIR)/tools/mkttf
$(MKTTF): tools/mkttf/mkttf.c src/include/rat/rfn.h third_party/stb/stb_truetype.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Isrc/include -Ithird_party/stb -o $@ $< -lm

# mktheme: packs a theme directory into one .theme file.
MKTHEME := $(BUILD_DIR)/tools/mktheme
$(MKTHEME): tools/mktheme/mktheme.c src/include/rat/theme.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Isrc/include -o $@ $<

# mkpcm: a 16-bit WAV to raw 22 kHz mono samples (a game's streamed music).
MKPCM := $(BUILD_DIR)/tools/mkpcm
$(MKPCM): tools/mkpcm/mkpcm.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -o $@ $<

# mkmusic: LeptOS GP's menu music, from the notes in it, as raw 22 kHz
# mono samples.
MKMUSIC := $(BUILD_DIR)/tools/mkmusic
$(MKMUSIC): tools/mkmusic/mkmusic.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -o $@ $< -lm

# mkicon: draws a letter tile as a 48x48 BMP.
MKICON := $(BUILD_DIR)/tools/mkicon
$(MKICON): tools/mkicon/mkicon.c src/include/rat/font4x8.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Isrc/include -o $@ $<

# intel-check: the Intel display backend against fake registers, on this
# machine (tools/intel-check). Not part of the build: make intel-check.
INTEL_CHECK := $(BUILD_DIR)/tools/intel-check
$(INTEL_CHECK): tools/intel-check/intel-check.c tools/intel-check/rat.h \
                src/user/programs/display/intel.c src/user/programs/display/gpu.h \
                src/include/rat/intel_gpu.h src/include/rat/display.h \
                src/user/lib/edid.c src/user/lib/edid.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Itools/intel-check -Isrc/user/lib -Isrc/include -o $@ $<

# intl-check: lib/intl.c (message translation) on this machine against
# glibc's gettext and Python's, on the same catalogs, and lib/intlfmt.c
# (numbers, dates) with the language files (tools/intl-check).
# Not part of the build: make intl-check.
INTL_CHECK       := $(BUILD_DIR)/tools/intl-check
INTL_CHECK_GLIBC := $(BUILD_DIR)/tools/intl-check-glibc
$(INTL_CHECK): tools/intl-check/intl-check.c src/user/lib/intl.c src/user/lib/intlfmt.c src/user/lib/libintl.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -DINTL_HOST -Isrc/user/lib -o $@ tools/intl-check/intl-check.c \
	    src/user/lib/intl.c src/user/lib/intlfmt.c
$(INTL_CHECK_GLIBC): tools/intl-check/intl-check.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -DGLIBC_REF -o $@ $<

.PHONY: intl-check
intl-check: $(INTL_CHECK) $(INTL_CHECK_GLIBC) $(wildcard src/lang/*.txt)
	rm -rf $(BUILD_DIR)/intl-check
	python3 tools/intl-check/intl-check.py $(INTL_CHECK) $(INTL_CHECK_GLIBC) $(BUILD_DIR)/intl-check

.PHONY: intel-check
intel-check: $(INTEL_CHECK)
	$(INTEL_CHECK)

# tcp-check: netd's TCP (src/user/programs/netd/tcp.c) on this machine, with
# a clock and a peer of its own: shut windows, keepalives, sends cut short,
# lost FINs (tools/tcp-check; stub/ stands in for the native rat.h).
# Not part of the build: make tcp-check.
TCP_CHECK := $(BUILD_DIR)/tools/tcp-check
$(TCP_CHECK): $(wildcard tools/tcp-check/*.c tools/tcp-check/stub/*.h) src/user/programs/netd/tcp.c \
              src/user/programs/netd/waiters.c src/user/programs/netd/netd.h src/include/rat/net.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Itools/tcp-check/stub -Isrc/user/programs/netd -Isrc/user/lib \
	    -Isrc/include -o $@ $< src/user/programs/netd/waiters.c

.PHONY: tcp-check
tcp-check: $(TCP_CHECK)
	$(TCP_CHECK)

# pim-check: libpim's synchronising (src/user/lib/pim/dav.c) against a CalDAV
# server that misbehaves (tools/pim-check/server.py), with the libcurl and
# libexpat of the sources built for this machine (no TLS: the server is here).
# Not part of the build: make pim-check.
PIM_CHECK      := $(BUILD_DIR)/tools/pim-check
PIM_CHECK_DIR  := $(BUILD_DIR)/tools/pim-check.o
PIM_CHECK_CURL := $(patsubst third_party/curl/lib/%.c,$(PIM_CHECK_DIR)/curl/%.o,$(shell find third_party/curl/lib -name '*.c'))
PIM_CHECK_XML  := $(patsubst %,$(PIM_CHECK_DIR)/expat/%.o,xmlparse xmlrole xmltok xcs random_dev_urandom)
$(PIM_CHECK_DIR)/curl_config.h: src/user/lib/curl/curl_config.h mk/tools.mk
	@mkdir -p $(dir $@)
	sed -e '/define USE_MBEDTLS/d' -e '/define CURL_CA_BUNDLE/d' -e '/define CURL_HAVE_ZLIB/d' \
	    -e '/define STDC_HEADERS/a #define HAVE_STRERROR_R 1\n#define HAVE_GLIBC_STRERROR_R 1' $< > $@
$(PIM_CHECK_DIR)/curl/%.o: third_party/curl/lib/%.c $(PIM_CHECK_DIR)/curl_config.h
	@mkdir -p $(dir $@)
	@$(HOSTCC) -O1 -g -w -D_GNU_SOURCE -DHAVE_CONFIG_H -DBUILDING_LIBCURL -DCURL_STATICLIB -I$(PIM_CHECK_DIR) \
	    -Ithird_party/curl/lib -Ithird_party/curl/include -c $< -o $@
$(PIM_CHECK_DIR)/expat/%.o: third_party/expat/lib/%.c mk/tools.mk
	@mkdir -p $(dir $@)
	@touch $(dir $@)expat_config.h
	@$(HOSTCC) -O1 -g -w -D_GNU_SOURCE -I$(dir $@) -DHAVE_MEMMOVE -DXML_NS -DXML_DTD -DXML_GE=1 -DXML_CONTEXT_BYTES=1024 \
	    -DBYTEORDER=1234 -DXML_DEV_URANDOM -c $< -o $@
$(PIM_CHECK): $(wildcard tools/pim-check/*.c src/user/lib/pim/*) src/user/lib/tz.c src/user/lib/tz.h $(PIM_CHECK_CURL) $(PIM_CHECK_XML)
	@mkdir -p $(dir $@)
	@$(HOSTCC) -std=gnu11 -O1 -g -Wall -fsanitize=address,undefined -D_GNU_SOURCE -DCURL_STATICLIB \
	    '-DZONES="$(CURDIR)/src/zoneinfo/zones.txt"' -Isrc/user/lib/pim -Isrc/user/lib -Isrc/include \
	    -Ithird_party/curl/include -Ithird_party/expat/lib -o $@ tools/pim-check/pim-check.c tools/pim-check/tz-host.c \
	    $(addprefix src/user/lib/pim/,tree.c time.c recur.c store.c) src/user/lib/tz.c $(PIM_CHECK_CURL) $(PIM_CHECK_XML) -lpthread

.PHONY: pim-check
pim-check: $(PIM_CHECK)
	python3 tools/pim-check/server.py $(PIM_CHECK)

# mail-check: Mail's threads (src/user/apps/mail/worker.c) and libmail against
# an IMAP and an SMTP server that misbehave (tools/mail-check; stub/ stands in
# for TLS: the servers are here). accounts.c is there for its directories'
# names; the windows it could open are left unlinked. make mail-check
# SLOW=slow also waits for a server that takes 70 seconds.
# Not part of the build: make mail-check.
MAIL_CHECK := $(BUILD_DIR)/tools/mail-check
$(MAIL_CHECK): $(wildcard tools/mail-check/*.c tools/mail-check/stub/* src/user/lib/mail/*) \
               $(addprefix src/user/apps/mail/,worker.c accounts.c app.h)
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O1 -g -Wall -Wno-format-truncation -no-pie -fsanitize=address,undefined -D_GNU_SOURCE= -Itools/mail-check/stub \
	    -Isrc/user/apps/mail -Isrc/user/lib/mail -Isrc/user/lib/mgf -Isrc/user/lib -Isrc/include -o $@ tools/mail-check/mail-check.c \
	    $(addprefix src/user/apps/mail/,worker.c accounts.c) $(wildcard src/user/lib/mail/*.c) -lpthread -Wl,--unresolved-symbols=ignore-all

.PHONY: mail-check
mail-check: $(MAIL_CHECK)
	python3 tools/mail-check/server.py $(MAIL_CHECK) $(SLOW)

# hid-check: the HID report descriptor parser (lib/hidparse.c) on this
# machine, against descriptors with known answers, and the mappings to the
# standard layout (lib/padmap.c) (tools/hid-check).
# Not part of the build: make hid-check.
HID_CHECK := $(BUILD_DIR)/tools/hid-check
$(HID_CHECK): tools/hid-check/hid-check.c src/user/lib/hidparse.c src/user/lib/hidparse.h \
              src/user/lib/padmap.c src/user/lib/padmap.h src/include/rat/pad.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Isrc/user/lib -Isrc/include -o $@ $<

.PHONY: hid-check
hid-check: $(HID_CHECK)
	$(HID_CHECK)

# xbox-check: xhcid's Xbox controller driver (src/user/programs/xhcid/xbox.c)
# on this machine: packets in, the state out, wake-up, acks and rumble
# packets (tools/xbox-check; stub/ stands in for the native rat.h).
# Not part of the build: make xbox-check.
XBOX_CHECK := $(BUILD_DIR)/tools/xbox-check
$(XBOX_CHECK): tools/xbox-check/xbox-check.c tools/xbox-check/stub/rat.h \
               src/user/programs/xhcid/xbox.c src/user/programs/xhcid/xbox.h \
               src/user/programs/xhcid/padfeed.h src/include/rat/pad.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Itools/xbox-check/stub -Isrc/include -o $@ $<

.PHONY: xbox-check
xbox-check: $(XBOX_CHECK)
	$(XBOX_CHECK)

# audiograph-check: audiod's graph of nodes and links (lib/audiograph.c) on
# this machine: the order, loops, the samples (tools/audiograph-check).
# Not part of the build: make audiograph-check.
AUDIOGRAPH_CHECK := $(BUILD_DIR)/tools/audiograph-check
$(AUDIOGRAPH_CHECK): tools/audiograph-check/audiograph-check.c src/user/lib/audiograph.c src/user/lib/audiograph.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -o $@ $<

.PHONY: audiograph-check
audiograph-check: $(AUDIOGRAPH_CHECK)
	$(AUDIOGRAPH_CHECK)

# speaker-check: audiod's speaker protection (lib/speaker.c) on this machine:
# the limiter, the filter, loudness, faults (tools/speaker-check). Not part
# of the build: make speaker-check.
SPEAKER_CHECK := $(BUILD_DIR)/tools/speaker-check
$(SPEAKER_CHECK): tools/speaker-check/speaker-check.c src/user/lib/speaker.c src/user/lib/speaker.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -o $@ $< -lm

.PHONY: speaker-check
speaker-check: $(SPEAKER_CHECK)
	$(SPEAKER_CHECK)

# audiorule-check: who may link what in the audio graph (lib/audiorule.c), on
# this machine (tools/audiorule-check). Not part of the build: make
# audiorule-check.
AUDIORULE_CHECK := $(BUILD_DIR)/tools/audiorule-check
$(AUDIORULE_CHECK): tools/audiorule-check/audiorule-check.c src/user/lib/audiorule.c src/user/lib/audiorule.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -o $@ $<

# wav-check: record's WAV files (src/user/apps/record/wav.c), on this machine
# (tools/wav-check). Not part of the build: make wav-check.
WAV_CHECK := $(BUILD_DIR)/tools/wav-check
$(WAV_CHECK): tools/wav-check/wav-check.c src/user/apps/record/wav.c src/user/apps/record/wav.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -o $@ $< -lm

.PHONY: wav-check
wav-check: $(WAV_CHECK)
	$(WAV_CHECK)

# echo-check: the echo of the devkit's c-soundcard template, on this machine
# (tools/echo-check). Not part of the build: make echo-check.
ECHO_CHECK := $(BUILD_DIR)/tools/echo-check
$(ECHO_CHECK): tools/echo-check/echo-check.c $(wildcard src/devkit/templates/c-soundcard/effect.*)
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -o $@ $< -lm

.PHONY: echo-check
echo-check: $(ECHO_CHECK)
	$(ECHO_CHECK)

# rtlimit-check: how long urgent threads may compute
# (src/kernel/process/rtlimit.c), on this machine (tools/rtlimit-check). Not
# part of the build: make rtlimit-check.
RTLIMIT_CHECK := $(BUILD_DIR)/tools/rtlimit-check
$(RTLIMIT_CHECK): tools/rtlimit-check/rtlimit-check.c $(wildcard src/kernel/process/rtlimit.*)
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -o $@ $<

.PHONY: rtlimit-check
rtlimit-check: $(RTLIMIT_CHECK)
	$(RTLIMIT_CHECK)

.PHONY: audiorule-check
audiorule-check: $(AUDIORULE_CHECK)
	$(AUDIORULE_CHECK)

# audiopatch-check: the remembered sound links (lib/audiopatch.c), and
# cables-check: which cable of the patch window is under the mouse
# (apps/patchbay/cables.c), on this machine. Not part of the build: make
# audiopatch-check, make cables-check.
AUDIOPATCH_CHECK := $(BUILD_DIR)/tools/audiopatch-check
$(AUDIOPATCH_CHECK): tools/audiopatch-check/audiopatch-check.c $(wildcard src/user/lib/audiopatch.*) src/include/rat/audio.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Isrc/include -o $@ $<

CABLES_CHECK := $(BUILD_DIR)/tools/cables-check
$(CABLES_CHECK): tools/cables-check/cables-check.c $(wildcard src/user/apps/patchbay/cables.*)
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -o $@ $< -lm

# eventq-check: window events for slow programs (lib/eventq.c). make eventq-check.
EVENTQ_CHECK := $(BUILD_DIR)/tools/eventq-check
$(EVENTQ_CHECK): tools/eventq-check/eventq-check.c $(wildcard src/user/lib/eventq.*) src/include/rat/window.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Isrc/include -o $@ $<

.PHONY: eventq-check
eventq-check: $(EVENTQ_CHECK)
	$(EVENTQ_CHECK)

.PHONY: audiopatch-check cables-check
audiopatch-check: $(AUDIOPATCH_CHECK)
	$(AUDIOPATCH_CHECK)
cables-check: $(CABLES_CHECK)
	$(CABLES_CHECK)
