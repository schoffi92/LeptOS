# src/packs/tests/pack.mk - builds tests.lapp (included by the top Makefile).
#
# The test programs. The boot checks in launch.list run them from
# /apps/tests once regd has mounted it; bin/ for anyone, sbin/ for the
# checks that need root (init runs those as root).
TESTS_LAPP := $(BUILD_DIR)/tests.lapp
PACKS += $(TESTS_LAPP)
TESTS_BIN  := argecho posixtest jsontest expattest lept2dtest pdfouttest officetest sheettest emailtest pimtest printtest luatest ptytest shtest termdemo socktest gittest ossltest linkstest libcurltest nslibtest \
              imgtest fttest vorbistest audiodectest webptest imagetest dltest tcctest ffitest cryptotest minisigntest pkgsigtest agetest sshsigtest mprotecttest replytest mmaptest oomtest mailtest nametest watchtest hardtest threadtest pthreadtest sigtest avxtest gltest sdltest fftest dynhello dyntest dynmissing intltest intlsystest radioserve tztest usertest disktest mkisotest mgftest canvastest gametest lsoundtest recordtest svcdemo privtest p90test jittest smptest rttest lagtest
# imgtest's images: the reference files of libjpeg's and libpng's own tests.
TESTS_DATA := third_party/libjpeg/testorig.jpg third_party/libjpeg/testprog.jpg third_party/libjpeg/testimg.ppm \
              third_party/libpng/pngtest.png
# minisigntest's files, made by minisign 2.0.1 on the build machine.
TESTS_MINISIGN := $(addprefix src/packs/tests/minisign/,message.txt message.txt.minisig message.txt.legacy.minisig \
                  message.txt.det.minisig message.txt.enc.minisig ref.pub ref.key enc.pub enc.key)
# The C sources /bin/tcc compiles at boot (launch.list) and on request.
TESTS_TCC  := src/packs/tests/tcc/hello.c src/packs/tests/tcc/window.c src/packs/tests/tcc/ffi.c
# Lua scripts the boot runs (/bin/lua /apps/tests/share/lua/<name>.lua).
TESTS_LUA  := src/packs/tests/lua/cliptest.lua src/packs/tests/lua/gfxwaittest.lua src/packs/tests/lua/gfximagetest.lua src/packs/tests/lua/gfxpadtest.lua src/packs/tests/lua/radiotest.lua src/packs/tests/lua/mgfluatest.lua src/packs/tests/lua/gameluatest.lua
# luapacktest: a pretend structured Lua pack (share/luapack), its lua.path.
TESTS_LUAPACK := src/packs/tests/luapack/manifest.json src/packs/tests/luapack/main.lua \
                 src/packs/tests/luapack/mods/m.lua src/packs/tests/luapack/mods/sub/init.lua \
                 src/packs/tests/luapack/src/hidden.lua src/packs/tests/luapack/apptest.lua \
                 src/packs/tests/luapack/tests/diff_test.lua src/packs/tests/luapack/runnertest.lua \
                 src/packs/tests/luapack/cmodtest.lua src/packs/tests/luapack/modtest.lua
# cmodtest's C module (src/packs/tests/luacmod/cmod.c, built by the apps'
# make: apps/lua/app.mk), in luapack and in luamodver, whose manifest wants
# another version of it.
TESTS_LUACMOD := $(BUILD_DIR)/user/luacmod/cmod.so
# privtest's programs and the pack's own libraries they need (LP6; built
# by the apps' make: apps/privtest/app.mk).
TESTS_PRIV := $(addprefix $(BUILD_DIR)/user/privtest/,privlib privescape libpriv.so libpriv2.so)
$(TESTS_PRIV): user ;
# (mkpack accepts dynmissing's library, missing on purpose, and the one
# privescape must not find: --needs-ok.)
TESTS_LUAMODVER := src/packs/tests/luamodver/manifest.json src/packs/tests/luamodver/tests/never_test.lua
# runnertest's project whose tests fail on purpose (share/luafail).
TESTS_LUAFAIL := src/packs/tests/luafail/tests/fail_test.lua src/packs/tests/luafail/tests/broken_test.lua
# gameluatest's pretend game (share/game: a manifest and achievements).
TESTS_GAME := src/packs/tests/game/manifest.json src/packs/tests/game/achievements.json
# agetest's files, made by age 1.4.0 on the build machine.
TESTS_AGE  := $(addprefix src/packs/tests/age/,agekey.txt agekey.pub message.txt message.txt.age message.txt.asc \
              lines.age pass16.age pass18.age pqonly.age)
# sshsigtest's files, made by OpenSSH's ssh-keygen and git on the build
# machine: a test key (only ever used here), and expected.txt, the ids of
# the signed commit and tag git makes with it.
TESTS_SSHSIG := $(addprefix src/packs/tests/sshsig/,id_ed25519 id_ed25519.pub allowed_signers allowed_other message.txt message.txt.sig expected.txt)
# pkgsigtest's packs, made to be refused (see pkgsigtest.c): hello.lapp
# unsigned, signed by a key /etc/pkg/keys does not have, and with an entry
# left out of SHA256SUMS.
TESTS_PKGSIG := $(addprefix $(BUILD_DIR)/pkgsig/,unsigned.lapp otherkey.lapp unlisted.lapp)
PKGSIG_OTHER_KEY := $(BUILD_DIR)/pkgsig/other.key
$(PKGSIG_OTHER_KEY): $(PACKKEY)
	@mkdir -p $(dir $@)
	$(PACKKEY) $@ $(BUILD_DIR)/pkgsig/other.pub
$(BUILD_DIR)/pkgsig/unsigned.lapp: $(MKPACK) $(BUILD_DIR)/user/hello.elf src/packs/hello/manifest.json
	@mkdir -p $(dir $@)
	PACK_KEY= $(MKPACK) $@ src/packs/hello/manifest.json bin/hello=$(BUILD_DIR)/user/hello.elf
$(BUILD_DIR)/pkgsig/otherkey.lapp: $(MKPACK) $(PKGSIG_OTHER_KEY) $(BUILD_DIR)/user/hello.elf src/packs/hello/manifest.json
	@mkdir -p $(dir $@)
	PACK_KEY=$(PKGSIG_OTHER_KEY) $(MKPACK) $@ src/packs/hello/manifest.json bin/hello=$(BUILD_DIR)/user/hello.elf
$(BUILD_DIR)/pkgsig/unlisted.lapp: $(MKPACK) $(BUILD_DIR)/user/hello.elf src/packs/hello/manifest.json
	@mkdir -p $(dir $@)
	$(MKPACK) --test-unlisted $@ src/packs/hello/manifest.json bin/hello=$(BUILD_DIR)/user/hello.elf
# patchtest's system patches (tools/mkpatch/mktestpatches.py): a small tree
# at "2027.1" and patches from it, good.lpatch signed with the build's
# patch key (trusted by /etc/patch/keys/build.pub), and three made to be
# refused: tampered, signed by another key, from another version.
TESTS_PATCH_DIR := $(BUILD_DIR)/patchtest
TESTS_PATCH := $(addprefix $(TESTS_PATCH_DIR)/,good.lpatch tampered.lpatch otherkey.lpatch wrongfrom.lpatch boot.lpatch prog.lpatch later.lpatch \
               from/bin/hello from/bin/old from/lib/libz.so.1.4.0 from/etc/os-release)
$(TESTS_PATCH_DIR)/.stamp: tools/mkpatch/mktestpatches.py tools/mkpatch/mkpatch.py $(PATCHSIGN) $(PACKKEY) $(PATCH_PUB)
	python3 tools/mkpatch/mktestpatches.py $(PATCHSIGN) $(PATCH_KEY) $(PACKKEY) $(TESTS_PATCH_DIR)
	@touch $@
$(TESTS_PATCH): $(TESTS_PATCH_DIR)/.stamp
	@test -f $@
# The pack's own translations (src/packs/tests/locale: intltest's strings),
# as locale/<lang>/LC_MESSAGES/tests.mo (mk/locale.mk).
TESTS_INTL := $(call pack_locale_mo,tests)
TESTS_SBIN := vmtest cliptest libpacktest svctest srvtest sudotest killtest mnttest ext2test fscktest ext2fscktest gpttest usbtest cdtest fattest boottest packtest regtest pkgtest audiotest nodetest nettest fwtest themetest modetest patchtest drvtest padtest
# devkittest is built by the devkit's leptos-cc, not by src/user, and
# installs two packs made from the devkit's templates, which ship at the
# drive's root (mk/devkit.mk makes all three; the paths are its
# DEVKIT_TEST, which is read after this file).
# ext2fscktest's volume: a 256 KiB ext2 (1 KiB blocks) with files in two
# levels of directories, one past the direct blocks, and a symbolic link;
# made by mkext2 and checked by ext2fsck, as the ext2 partition is. Packs
# store files as they are, and the drive has little room: the zeros after
# the last used block are cut off (to a 4 KiB boundary), and the test puts
# them back.
TESTS_FSCK_IMG := $(BUILD_DIR)/fsck/ext2.img
$(TESTS_FSCK_IMG): $(MKEXT2) $(EXT2FSCK)
	@mkdir -p $(dir $@)
	@printf 'a small file\n' > $(dir $@)a.txt
	@seq 1 6000 > $(dir $@)big.bin
	@seq 1 1000 | head -c 3000 > $(dir $@)b.txt
	@seq 5000 6000 | head -c 2500 > $(dir $@)c.txt
	@rm -f $@
	$(MKEXT2) -b 1024 -L fsckext2 $@ 256K a.txt=$(dir $@)a.txt big.bin=$(dir $@)big.bin \
	    dir/b.txt=$(dir $@)b.txt dir/sub/c.txt=$(dir $@)c.txt link@dir/sub/c.txt
	$(EXT2FSCK) -fn $@ || { rm -f $@; exit 1; }
	@last=$$(cmp -l $@ /dev/zero 2>/dev/null | tail -1 | awk '{print $$1}'); \
	    truncate -s $$(( (last + 4095) / 4096 * 4096 )) $@
# fftest's clips, if `make media-samples` made them (mk/media.mk): in
# share/media, with their list and reference .framemd5 files.
TESTS_DEVKIT := $(abspath $(BUILD_DIR))/devkit-test
# libpacktest's packs (LP7), loose on the drive: a library pack, apps that
# need it (tlibnew a newer one than it has), and a library pack that would
# replace the system's libz.so.1 (src/packs/tests/libpack/*.json).
TLIB_BUILD := $(BUILD_DIR)/user/libpacktest
TLIB_PACKS := $(addprefix $(BUILD_DIR)/libpack/,tlib.lapp tlibapp.lapp tlibnew.lapp tlibbad.lapp)
LOOSE_PACKS += $(TLIB_PACKS)
$(TLIB_BUILD)/libtlib.so.1.2.0 $(TLIB_BUILD)/tlibapp: user ;
$(BUILD_DIR)/libpack/tlib.lapp: $(MKPACK) src/packs/tests/libpack/tlib.json src/packs/tests/libpack/tlibmod.lua \
                                $(TLIB_BUILD)/libtlib.so.1.2.0
	@mkdir -p $(dir $@)
	$(MKPACK) --strict $@ src/packs/tests/libpack/tlib.json lib/libtlib.so.1.2.0=$(TLIB_BUILD)/libtlib.so.1.2.0 \
	    lib/lua/tlibmod.lua=src/packs/tests/libpack/tlibmod.lua
$(BUILD_DIR)/libpack/tlibapp.lapp $(BUILD_DIR)/libpack/tlibnew.lapp: $(BUILD_DIR)/libpack/%.lapp: $(MKPACK) \
                                src/packs/tests/libpack/%.json $(TLIB_BUILD)/tlibapp
	@mkdir -p $(dir $@)
	$(MKPACK) --strict $@ src/packs/tests/libpack/$*.json bin/tlibapp=$(TLIB_BUILD)/tlibapp
$(BUILD_DIR)/libpack/tlibbad.lapp: $(MKPACK) src/packs/tests/libpack/tlibbad.json $(TLIB_BUILD)/libtlib.so.1.2.0
	@mkdir -p $(dir $@)
	$(MKPACK) $@ src/packs/tests/libpack/tlibbad.json lib/libz.so.1=$(TLIB_BUILD)/libtlib.so.1.2.0
LOOSE_PACKS  += $(TESTS_DEVKIT)/dkcounter.lapp $(TESTS_DEVKIT)/dkwindow.lapp $(TESTS_DEVKIT)/dkcmod.lapp $(TESTS_DEVKIT)/dklib.lapp $(TESTS_DEVKIT)/dksound.lapp
$(TESTS_LAPP): $(MKPACK) src/packs/tests/manifest.json src/packs/tests/tests.list \
               $(addprefix $(DP)/,$(TESTS_BIN) $(TESTS_SBIN)) $(TESTS_DATA) $(TESTS_TCC) $(TESTS_LUA) $(TESTS_GAME) $(TESTS_LUAPACK) $(TESTS_LUAFAIL) $(TESTS_LUAMODVER) $(TESTS_LUACMOD) $(TESTS_PRIV) $(TESTS_MINISIGN) $(TESTS_PKGSIG) $(TESTS_AGE) $(TESTS_SSHSIG) \
               $(TESTS_FSCK_IMG) $(TESTS_DEVKIT)/devkittest $(TESTS_INTL) $(MEDIA_FILES) $(TESTS_PATCH)
	$(MKPACK) --needs-ok=libdynmissing.so --needs-ok=libpriv.so $@ src/packs/tests/manifest.json \
	    $(foreach p,$(TESTS_BIN),bin/$(p)=$(DP)/$(p)) \
	    $(foreach p,$(TESTS_SBIN),sbin/$(p)=$(DP)/$(p)) \
	    sbin/devkittest=$(TESTS_DEVKIT)/devkittest \
	    $(foreach f,$(TESTS_DATA),share/imgtest/$(notdir $(f))=$(f)) \
	    $(foreach f,$(TESTS_TCC),share/tcc/$(notdir $(f))=$(f)) \
	    $(foreach f,$(TESTS_LUA),share/lua/$(notdir $(f))=$(f)) \
	    $(foreach f,$(TESTS_GAME),share/game/$(notdir $(f))=$(f)) \
	    $(foreach f,$(TESTS_LUAPACK),share/luapack/$(patsubst src/packs/tests/luapack/%,%,$(f))=$(f)) \
	    $(foreach f,$(TESTS_LUAFAIL),share/luafail/$(patsubst src/packs/tests/luafail/%,%,$(f))=$(f)) \
	    $(foreach f,$(TESTS_LUAMODVER),share/luamodver/$(patsubst src/packs/tests/luamodver/%,%,$(f))=$(f)) \
	    share/luapack/lib/lua/cmod.so=$(TESTS_LUACMOD) share/luamodver/lib/lua/cmod.so=$(TESTS_LUACMOD) \
	    $(foreach f,$(TESTS_PRIV),$(if $(filter %.so,$(f)),lib,bin)/$(notdir $(f))=$(f)) \
	    $(foreach f,$(TESTS_MINISIGN),share/minisign/$(notdir $(f))=$(f)) \
	    $(foreach f,$(TESTS_PKGSIG),share/pkgsig/$(notdir $(f))=$(f)) \
	    $(foreach f,$(TESTS_AGE),share/age/$(notdir $(f))=$(f)) \
	    $(foreach f,$(TESTS_SSHSIG),share/sshsig/$(notdir $(f))=$(f)) \
	    $(foreach f,$(TESTS_PATCH),share/patchtest/$(patsubst $(TESTS_PATCH_DIR)/%,%,$(f))=$(f)) \
	    $(call pack_locale,tests) share/tests.list=src/packs/tests/tests.list \
	    share/fsck/ext2.img=$(TESTS_FSCK_IMG) \
	    $(foreach f,$(MEDIA_FILES),share/media/$(notdir $(f))=$(f))
