# mk/locale.mk - translations: catalogs built from .po files, and make pot
# (docs/localization.md). Included by the top Makefile before the packs.
#
# A translation domain is a folder with a POTFILES file in it: the source
# files whose marked strings (_("..."), ngettext, pgettext, ...) belong to
# the domain, one path a line, from the top of the repository; # starts a
# comment. Qt Designer forms (.ui) may be listed too: their text is found
# by the rules in src/locale/ui.its, and formdlg translates it when it
# shows the form. Beside it:
#
#   <domain>.pot   the template: every marked string, made by make pot
#                  (kept in git, for translators)
#   <lang>.po      a translation, de.po, hu.po, pt_BR.po; make pot merges
#                  new and changed strings into it (msgmerge)
#
# System domains are src/locale/<domain>/: their catalogs go to the drive,
# /usr/share/locale/<lang>/LC_MESSAGES/<domain>.mo, where gettext looks.
# A pack's is src/packs/<pack>/locale/ (the domain is the pack's name): its
# catalogs go in the pack, under locale/ (see pack_locale below), and the
# app binds its domain there: bindtextdomain("<pack>", "/apps/<pack>/locale").
#
# Catalogs are compiled with msgfmt -c (GNU gettext), which also checks
# them: a broken .po, or a translation whose % conversions differ from the
# English ones (#, c-format), fails the build. Untranslated and fuzzy
# entries are left out: those strings stay English.

MSGFMT    ?= msgfmt
XGETTEXT  ?= xgettext
MSGMERGE  ?= msgmerge
LOCALE_OUT := $(BUILD_DIR)/locale

# The keywords that mark a string, beyond xgettext's own (for C: gettext,
# ngettext, pgettext, npgettext and their d/dc forms): _("...") and
# N_("...") (marked only, translated later, as in a table of constants),
# and ngettext("...", "...", n) for Lua (sys.gettext's second function).
# xgettext tells the language by the file's extension (.c, .h; .lua).
# A comment starting TRANSLATORS: just before a string goes in the
# template with it, for the translator.
LOCALE_VERSION   := $(shell sed -n 's/^VERSION_ID="\(.*\)"/\1/p' src/drive/etc/os-release)
XGETTEXT_FLAGS   := --keyword=_ --keyword=N_ --keyword=ngettext:1,2 --from-code=UTF-8 \
                    --add-comments=TRANSLATORS: --sort-by-file \
                    --package-name=LeptOS --package-version=$(LOCALE_VERSION) --msgid-bugs-address="the LeptOS repository"

# ---- system domains -------------------------------------------------------

LOCALE_DOMAINS := $(patsubst src/locale/%/POTFILES,%,$(wildcard src/locale/*/POTFILES))
LOCALE_PO      := $(foreach d,$(LOCALE_DOMAINS),$(wildcard src/locale/$(d)/*.po))
# src/locale/<domain>/<lang>.po -> $(LOCALE_OUT)/<lang>/LC_MESSAGES/<domain>.mo
locale_mo = $(LOCALE_OUT)/$(basename $(notdir $(1)))/LC_MESSAGES/$(notdir $(patsubst %/,%,$(dir $(1)))).mo
LOCALE_MO      := $(foreach p,$(LOCALE_PO),$(call locale_mo,$(p)))
LOCALE_LANGS   := $(sort $(foreach p,$(LOCALE_PO),$(basename $(notdir $(p)))))

define locale_mo_rule
$(call locale_mo,$(1)): $(1)
	@mkdir -p $$(dir $$@)
	$(MSGFMT) -c -o $$@ $$<
endef
$(foreach p,$(LOCALE_PO),$(eval $(call locale_mo_rule,$(p))))

# On the drive (mk/drive.mk): readable by everyone, changed only by root.
DRIVE_LOCALE_ARGS := usr/share/locale/:0755 \
                     $(foreach l,$(LOCALE_LANGS),usr/share/locale/$(l)/:0755 usr/share/locale/$(l)/LC_MESSAGES/:0755) \
                     $(foreach p,$(LOCALE_PO),$(patsubst $(LOCALE_OUT)/%,usr/share/locale/%,$(call locale_mo,$(p))):0644=$(call locale_mo,$(p)))

# ---- a pack's domain ------------------------------------------------------

# $(call pack_locale_mo,<pack>): the catalogs of src/packs/<pack>/locale,
# built under $(LOCALE_OUT)/pack/<pack>/; a pack lists them as
# prerequisites. $(call pack_locale,<pack>): the mkpack arguments that put
# them in the pack as locale/<lang>/LC_MESSAGES/<pack>.mo.
pack_locale_po = $(wildcard src/packs/$(1)/locale/*.po)
pack_locale_mo = $(foreach p,$(call pack_locale_po,$(1)),$(LOCALE_OUT)/pack/$(1)/$(basename $(notdir $(p)))/LC_MESSAGES/$(1).mo)
pack_locale    = $(foreach m,$(call pack_locale_mo,$(1)),$(patsubst $(LOCALE_OUT)/pack/$(1)/%,locale/%,$(m))=$(m))

PACK_LOCALE_DIRS := $(patsubst %/POTFILES,%,$(wildcard src/packs/*/locale/POTFILES))
define pack_mo_rule
$(LOCALE_OUT)/pack/$(1)/$(basename $(notdir $(2)))/LC_MESSAGES/$(1).mo: $(2)
	@mkdir -p $$(dir $$@)
	$(MSGFMT) -c -o $$@ $$<
endef
$(foreach d,$(PACK_LOCALE_DIRS),$(foreach p,$(wildcard $(d)/*.po),\
    $(eval $(call pack_mo_rule,$(word 3,$(subst /, ,$(d))),$(p)))))

# ---- make pot -------------------------------------------------------------

# For every domain (a system one or a pack's): the template from the
# sources, then each translation brought up to date with it. A template
# only rewritten when more than its date changed, so an unchanged source
# leaves git clean.
POT_DIRS := $(patsubst %/POTFILES,%,$(wildcard src/locale/*/POTFILES)) $(PACK_LOCALE_DIRS)
.PHONY: pot
pot:
	@mkdir -p $(BUILD_DIR)
	@set -e; for dir in $(POT_DIRS); do \
	    case $$dir in src/packs/*) domain=$$(echo $$dir | cut -d/ -f3);; *) domain=$$(basename $$dir);; esac; \
	    pot=$$dir/$$domain.pot; \
	    grep -v '^[[:space:]]*\(#\|$$\)' $$dir/POTFILES > $(BUILD_DIR)/potfiles.all; \
	    grep -v '\.ui$$' $(BUILD_DIR)/potfiles.all > $(BUILD_DIR)/potfiles.tmp || true; \
	    grep '\.ui$$' $(BUILD_DIR)/potfiles.all > $(BUILD_DIR)/potfiles.ui || true; \
	    rm -f $(BUILD_DIR)/pot.tmp; \
	    if [ -s $(BUILD_DIR)/potfiles.tmp ]; then \
	        $(XGETTEXT) $(XGETTEXT_FLAGS) -f $(BUILD_DIR)/potfiles.tmp -o $(BUILD_DIR)/pot.tmp; \
	    fi; \
	    if [ -s $(BUILD_DIR)/potfiles.ui ]; then \
	        $(XGETTEXT) $(XGETTEXT_FLAGS) --its=src/locale/ui.its $$([ -f $(BUILD_DIR)/pot.tmp ] && echo -j) \
	            -f $(BUILD_DIR)/potfiles.ui -o $(BUILD_DIR)/pot.tmp; \
	    fi; \
	    if [ -f $$pot ] && diff -q -I '^"POT-Creation-Date:' $$pot $(BUILD_DIR)/pot.tmp > /dev/null; then \
	        echo "$$pot: unchanged"; \
	    else \
	        cp $(BUILD_DIR)/pot.tmp $$pot; echo "$$pot: updated"; \
	    fi; \
	    for po in $$dir/*.po; do \
	        [ -f $$po ] || continue; \
	        $(MSGMERGE) -q -U --backup=none $$po $$pot; \
	        printf '%s: ' $$po; $(MSGFMT) -c --statistics -o /dev/null $$po; \
	    done; \
	done; rm -f $(BUILD_DIR)/potfiles.all $(BUILD_DIR)/potfiles.tmp $(BUILD_DIR)/potfiles.ui $(BUILD_DIR)/pot.tmp
