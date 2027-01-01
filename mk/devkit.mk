# mk/devkit.mk - the devkit: what a developer needs to write LeptOS apps
# elsewhere (included by the top Makefile, after mk/drive.mk).
#
#   make devkit         devkit/ in the checkout: headers, libraries to link
#                       against, leptos-cc, mkpack, documents, templates,
#                       and the simulator (sim/, bin/leptos-sim)
#   make devkit-check   build and pack every template with it, from a copy
#                       outside the repository
#
# devkit/ is made, not edited: its sources are src/devkit (scripts,
# templates, its own documents), docs/ (the system's documents), and the
# build (headers from the devroot, stripped libraries, host tools). It is
# never committed. tools/mkdevkit.sh puts it together in the build tree
# ($(DEVKIT_BUILD)), and `make devkit` copies that into the checkout.
#
# Every build also uses it, as a developer would: the tests pack's
# devkittest is compiled by its leptos-cc, and two packs made from its
# templates ship at the drive's root for devkittest to install
# (docs/devkit.md, "Tests").
DEVKIT_DIR     := devkit
DEVKIT_BUILD   := $(abspath $(BUILD_DIR))/devkit
DEVKIT_TEST    := $(abspath $(BUILD_DIR))/devkit-test
DEVKIT_VERSION := $(shell sed -n 's/^VERSION="\(.*\)"/\1/p' src/drive/etc/os-release)
DEVKIT_LIBS    := $(foreach x,$(SHLIB_NAMES),$(DP)/lib$(x).so)
DEVKIT_INPUTS  := $(shell find src/devkit -type f) tools/mkdevkit.sh tools/mkpc.sh tools/md2html.py \
                  $(addprefix docs/,manifest.md gfx_api.md mgf.md lept2d.md office.md sheet.md mail.md pim.md printing.md pack_keys.md tinycc.md form_dialog.md file_types.md threads.md virtual-machines.md sdl2.md \
                                    opengl.md video.md lua_api.md clipboard.md screenshots.md desktop.md gamepads.md \
                                    porting-games.md games.md daemons.md sound.md shared_libraries.md)

.PHONY: devkit devkit-check

$(DEVKIT_BUILD)/.devkit: $(DEVROOT)/.stamp $(DEVKIT_LIBS) $(MKPACK) $(PACKKEY) $(DEVKIT_INPUTS) $(LICENSE_STAMP) mk/devkit.mk \
                         mk/libversions.mk
	sh tools/mkdevkit.sh $(DEVKIT_BUILD) $(DEVROOT) $(DP) $(MKPACK) $(PACKKEY) "$(DEVKIT_VERSION)" \
	    "$(SHLIB_LINK_ORDER)" "$(SHLIB_NAMES)"

# The simulator (src/sim; the devkit's docs/simulator.md), in sim/<host>:
# for Linux, and for Windows when MinGW-w64 is here. Each host is a make
# run of its own (SIM_HOST), so they are made by make again, each time
# (nothing to do when they are up to date). The boot test's packs need
# only the devkit without it.
DEVKIT_SIM_HOSTS ?= linux $(if $(shell command -v x86_64-w64-mingw32-gcc 2>/dev/null),windows)
.PHONY: devkit-sim
devkit-sim: $(DEVKIT_BUILD)/.devkit
	@for h in $(DEVKIT_SIM_HOSTS); do $(MAKE) --no-print-directory SIM_HOST=$$h sim || exit 1; done
	sh tools/mkdevkit.sh --sim $(DEVKIT_BUILD) $(foreach h,$(DEVKIT_SIM_HOSTS),$(h)=$(abspath $(BUILD_DIR))/sim/$(h))

devkit: $(DEVKIT_DIR)/.devkit
$(DEVKIT_DIR)/.devkit: $(DEVKIT_BUILD)/.devkit devkit-sim
	sh tools/mkdevkit.sh --copy $(DEVKIT_BUILD) $(DEVKIT_DIR)

devkit-check: devkit-sim
	sh tools/devkit-check.sh $(DEVKIT_BUILD) $(DEVKIT_TEST)/check

# The boot test's program and packs (src/packs/tests/pack.mk names them).
# The templates' Makefiles are run as a developer runs them: without this
# make's flags, signing with PACK_KEY (exported by mk/tools.mk).
DEVKIT_TEST_BIN := $(DEVKIT_TEST)/devkittest
DEVKIT_RUN      := env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL

$(DEVKIT_TEST_BIN): src/packs/tests/devkit/devkittest.c $(DEVKIT_BUILD)/.devkit
	@mkdir -p $(dir $@)
	$(DEVKIT_BUILD)/bin/leptos-cc -O2 -Wall -Wextra -Werror -o $@.elf $<
	strip -o $@ $@.elf

# dkcounter.lapp from lua-window, dkwindow.lapp from c-window.
$(DEVKIT_TEST)/dkcounter.lapp: $(DEVKIT_BUILD)/.devkit
	@mkdir -p $(DEVKIT_TEST)
	rm -rf $(DEVKIT_TEST)/dkcounter
	cd $(DEVKIT_TEST) && $(DEVKIT_BUILD)/bin/lapp-new lua-window dkcounter "Devkit Counter" > /dev/null
	$(DEVKIT_RUN) make -s -C $(DEVKIT_TEST)/dkcounter lapp
	cp $(DEVKIT_TEST)/dkcounter/dkcounter.lapp $@
# dkcmod.lapp from lua-cmodule: a C module by leptos-cc -shared, whose
# tests devkittest runs on LeptOS (lua --test /apps/dkcmod).
$(DEVKIT_TEST)/dkcmod.lapp: $(DEVKIT_BUILD)/.devkit
	@mkdir -p $(DEVKIT_TEST)
	rm -rf $(DEVKIT_TEST)/dkcmod
	cd $(DEVKIT_TEST) && $(DEVKIT_BUILD)/bin/lapp-new lua-cmodule dkcmod "Devkit C Module" > /dev/null
	$(DEVKIT_RUN) make -s -C $(DEVKIT_TEST)/dkcmod all lapp
	cp $(DEVKIT_TEST)/dkcmod/dkcmod.lapp $@
# dklib.lapp from c-libapp: a program and a library of the pack's own
# (lib/libdklib.so), which devkittest runs on LeptOS.
$(DEVKIT_TEST)/dklib.lapp: $(DEVKIT_BUILD)/.devkit
	@mkdir -p $(DEVKIT_TEST)
	rm -rf $(DEVKIT_TEST)/dklib
	cd $(DEVKIT_TEST) && $(DEVKIT_BUILD)/bin/lapp-new c-libapp dklib "Devkit Library App" > /dev/null
	$(DEVKIT_RUN) make -s -C $(DEVKIT_TEST)/dklib all lapp
	cp $(DEVKIT_TEST)/dklib/dklib.lapp $@
# dksound.lapp from c-soundcard: devkittest runs it for two seconds.
$(DEVKIT_TEST)/dksound.lapp: $(DEVKIT_BUILD)/.devkit
	@mkdir -p $(DEVKIT_TEST)
	rm -rf $(DEVKIT_TEST)/dksound
	cd $(DEVKIT_TEST) && $(DEVKIT_BUILD)/bin/lapp-new c-soundcard dksound "Devkit Sound Card" > /dev/null
	$(DEVKIT_RUN) make -s -C $(DEVKIT_TEST)/dksound dksound lapp
	cp $(DEVKIT_TEST)/dksound/dksound.lapp $@
$(DEVKIT_TEST)/dkwindow.lapp: $(DEVKIT_BUILD)/.devkit
	@mkdir -p $(DEVKIT_TEST)
	rm -rf $(DEVKIT_TEST)/dkwindow
	cd $(DEVKIT_TEST) && $(DEVKIT_BUILD)/bin/lapp-new c-window dkwindow "Devkit Window" > /dev/null
	$(DEVKIT_RUN) make -s -C $(DEVKIT_TEST)/dkwindow dkwindow lapp
	cp $(DEVKIT_TEST)/dkwindow/dkwindow.lapp $@
