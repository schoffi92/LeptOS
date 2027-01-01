# mk/patch.mk - LeptOS releases and system patches (docs/patching.md).
#
#   make release
#       build/release/<version>/: a snapshot of this build, files.txt (every
#       file, link and boot module on the drive, with mode, owner and
#       SHA-256) and a copy of each. Keep it: a later build is patched from
#       it. <version> is VERSION_ID in src/drive/etc/os-release.
#
#   make patch FROM=build/release/2027.1
#       build/leptos-2027.1-to-<version>.lpatch: what takes a system from
#       that release to this build, signed with PATCH_KEY (mk/tools.mk).
#       PATCH_NOTES=<file>     the description the update window shows
#       PATCH_NOTES_LANG="hu=<file> de=<file>"   ... in other languages
#       PATCH_TO=<version>     the version it goes to, if not os-release's
#                              (two builds of one version, for the tests)
#       PATCH_KIND=security|fix|other   what it is for
#       PATCH_ALLOW_ETC=<paths> /etc files it may carry after all

LEPTOS_VERSION := $(shell sed -n 's/^VERSION_ID="*\([^"]*\)"*$$/\1/p' src/drive/etc/os-release)
RELEASE_DIR    := $(OUT_DIR)/release/$(LEPTOS_VERSION)
RELEASE_ITEMS  := $(BUILD_DIR)/release-items.txt
# The boot modules: what the boot partition holds, as mkbootdisk lists it
# for make disk and leptinstall's layout (the images and packs are left
# out by mkpatch.py: the drive's files and pkg cover them).
RELEASE_BOOT   := $(BUILD_DIR)/release-boot.txt
MKPATCH        := python3 tools/mkpatch/mkpatch.py
empty :=
space := $(empty) $(empty)
define newline


endef

# The drive's items, one per line (make's $(file), not a shell: thousands);
# the development headers' item is a find the shell runs, as for the drive.
release-items: $(DRIVE) $(ISO) $(MKBOOTDISK)
	$(file > $(RELEASE_ITEMS),$(subst $(space),$(newline),$(strip $(filter-out $(DRIVE_DEV_ARGS),$(DRIVE_ITEMS)))))
	(cd $(DEVROOT) && find usr -type f -printf '%p:0644=$(DEVROOT)/%p\n') >> $(RELEASE_ITEMS)
	$(MKBOOTDISK) items $(ISO_GRUB_CFG) $(ISO_DIR)/boot > $(RELEASE_BOOT)

release: iso release-items
	$(MKPATCH) release $(RELEASE_DIR) $(LEPTOS_VERSION) $(RELEASE_ITEMS) --boot-items $(RELEASE_BOOT)

# The current build as a release in BUILD_DIR, then the patch from FROM.
patch: iso release-items $(PATCHSIGN) $(PATCH_PUB)
	@test -n "$(FROM)" || { echo "make patch FROM=build/release/<version>: the release to patch from"; exit 1; }
	$(MKPATCH) release $(BUILD_DIR)/release-current $(LEPTOS_VERSION) $(RELEASE_ITEMS) --boot-items $(RELEASE_BOOT)
	$(MKPATCH) patch --from $(FROM) --to $(BUILD_DIR)/release-current --key $(PATCH_KEY) --sign $(PATCHSIGN) \
	    --out $(OUT_DIR) $(if $(PATCH_TO),--to-version $(PATCH_TO)) $(if $(PATCH_KIND),--kind $(PATCH_KIND)) $(if $(PATCH_NOTES),--notes $(PATCH_NOTES)) \
	    $(foreach n,$(PATCH_NOTES_LANG),--notes-lang $(n)) \
	    $(foreach p,$(PATCH_ALLOW_ETC),--allow-etc $(p))

# The host test of mkpatch.py and patchsign: two small releases, a patch
# between them with a throwaway key, its layout, hashes and signature.
patch-check: $(PACKKEY) $(PATCHSIGN)
	python3 tools/mkpatch/patchcheck.py $(PACKKEY) $(PATCHSIGN) $(BUILD_DIR)/patch-check

.PHONY: release release-items patch patch-check
