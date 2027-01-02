# mk/site.mk - LeptOS's own update source (docs/patching.md, "The update
# source").
#
#   make update-site
#       build/site/: what belongs on the web server at UPDATE_URL
#       (mk/drive.mk): the packs of the ISO, without the test packs, and
#       their list, signed with PACK_KEY, and the home page. Upload packs/
#       and patches/ first, index.json and index.json.minisig last.
#         packs/2027.1/      the oldest LeptOS these packs run on
#         patches/2027.1/    the LeptOS these patches are put on
#       Packs of releases before, in release/packs/<version>/ (copied there
#       from build/site/packs/ after each release), are offered too: an
#       older LeptOS goes on getting its apps.
#       SITE_PORTS="<a.lapp> ..."       packs of programs by others, built in
#                                       the DevKit's ports/ with this PACK_KEY:
#                                       those in release/ports/ unless named
#       SITE_PATCHES="<a.lpatch> ..."   the system patches to offer
#       SITE_DAYS=90                    how long the list is good
#       SITE_NEEDS_OS=2027.1            the oldest LeptOS the packs run on: this
#                                       one, unless they were tried on an older
#
# The home page is src/site/index.html. It offers the ISO once
# pack_release.bat has made release/leptos-<version>.iso and its .sha256, and
# says that it is coming before that. Its picture is release/desktop.png, if
# there is one (not in the repository). src/site/categories sorts the apps, and
# src/site/SOURCES.txt says where the source code of all of them is.
#
# Made anew each time, so it holds nothing old. The keys' paths are in
# repo.json, which stays in BUILD_DIR.
SITE_DIR   := $(OUT_DIR)/site
SITE_WORK  := $(BUILD_DIR)/site
SITE_DAYS  ?= 90
SITE_NEEDS_OS ?= $(LEPTOS_VERSION)
SITE_PORTS ?= $(wildcard release/ports/*.lapp)
SITE_ISO   := release/leptos-$(LEPTOS_VERSION).iso
SITE_PACKS := $(filter-out $(BUILD_DIR)/tests.lapp $(BUILD_DIR)/greet.lapp,$(ISO_PACKS))

# mkrepo, the Software Center's, for this machine, and the minisign it runs.
MKREPO        := $(BUILD_DIR)/tools/mkrepo
HOST_MINISIGN := $(BUILD_DIR)/tools/minisign
SOFTWARE_DIR  := src/packs/software/src
$(MKREPO): $(addprefix $(SOFTWARE_DIR)/,mkrepo.c common.c common.h) third_party/cJSON/cJSON.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Ithird_party/cJSON -o $@ \
	    $(SOFTWARE_DIR)/mkrepo.c $(SOFTWARE_DIR)/common.c third_party/cJSON/cJSON.c -lz -lm
$(HOST_MINISIGN): src/user/apps/minisign/minisign.c $(HOST_SIGN_SRC) src/user/lib/minisig.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra $(HOST_SIGN_CFLAGS) -o $@ src/user/apps/minisign/minisign.c $(HOST_SIGN_SRC)

# The list of before stays in SITE_WORK: a list's number has to grow.
update-site: src/site/index.html src/site/categories src/site/SOURCES.txt $(SITE_PACKS) $(SITE_PORTS) $(SITE_PATCHES) $(MKREPO) $(HOST_MINISIGN) $(PACK_PUB) $(PATCH_PUB)
	rm -rf $(SITE_WORK)/packs $(SITE_WORK)/patches $(SITE_WORK)/info $(SITE_DIR)
	mkdir -p $(SITE_WORK)/packs $(SITE_WORK)/patches $(SITE_WORK)/info $(SITE_DIR)
	mkdir -p $(SITE_WORK)/packs/$(SITE_NEEDS_OS)
	cp $(SITE_PACKS) $(SITE_PORTS) $(SITE_WORK)/packs/$(SITE_NEEDS_OS)/
	for d in release/packs/*/; do \
	    if [ -d "$$d" ] && [ "$$(basename "$$d")" != '$(SITE_NEEDS_OS)' ]; then cp -r "$$d" $(SITE_WORK)/packs/ || exit 1; fi; done
	for p in $(SITE_PATCHES); do \
	    v=$$(python3 -c 'import json, sys, zipfile; print(json.loads(zipfile.ZipFile(sys.argv[1]).read("manifest.json"))["from"])' "$$p") && \
	    mkdir -p "$(SITE_WORK)/patches/$$v" && cp "$$p" "$(SITE_WORK)/patches/$$v/" || exit 1; done
	sed -n 's/^\([A-Z][^:#]*\): */\1:/p' src/site/categories | while IFS=: read -r c names; do \
	    for n in $$names; do printf '{ "category": "%s" }\n' "$$c" > $(SITE_WORK)/info/$$n.json || exit 1; done; done
	printf '{ "id": "leptos", "title": "LeptOS", "days": %s, "needs_os": "%s",\n  "app_key": "%s", "app_pub": "%s", "system_pub": "%s" }\n' \
	    '$(SITE_DAYS)' '$(SITE_NEEDS_OS)' '$(PACK_KEY)' '$(abspath $(PACK_PUB))' '$(abspath $(PATCH_PUB))' > $(SITE_WORK)/repo.json
	PATH="$(abspath $(dir $(HOST_MINISIGN))):$$PATH" $(MKREPO) $(SITE_WORK)
	cp -r $(SITE_WORK)/packs $(SITE_WORK)/patches $(SITE_WORK)/index.json $(SITE_WORK)/index.json.minisig src/site/SOURCES.txt $(SITE_DIR)/
	drop() { set -- "$$@" -e "/<!--$$1-->/,/<!--\/$$1-->/d"; shift; sed "$$@"; }; \
	if [ -f $(SITE_ISO) ] && [ -f $(SITE_ISO).sha256 ]; then \
	    (cd release && sha256sum -c $(notdir $(SITE_ISO)).sha256) >&2 || exit 1; \
	    drop coming -e 's/@VERSION@/$(LEPTOS_VERSION)/g' -e "s/@SHA256@/$$(cut -d' ' -f1 $(SITE_ISO).sha256)/" \
	        -e "s/@SIZE@/$$(($$(stat -c %s $(SITE_ISO)) / 1000000))/" src/site/index.html; \
	else drop released src/site/index.html; fi > $(SITE_WORK)/page || exit 1; \
	if [ -f release/desktop.png ]; then cp release/desktop.png $(SITE_DIR)/; cat $(SITE_WORK)/page; \
	else drop picture $(SITE_WORK)/page; fi | sed '/^<!--\/*[a-z]*-->$$/d' > $(SITE_DIR)/index.html

.PHONY: update-site
