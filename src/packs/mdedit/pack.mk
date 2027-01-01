# src/packs/mdedit/pack.mk - builds mdedit.lapp (included by the top Makefile).
#
# The Markdown editor: the program, an example document and its
# translations (src/packs/mdedit/locale, domain "mdedit"; mk/locale.mk).
MARKDOWN_LAPP := $(BUILD_DIR)/mdedit.lapp
PACKS += $(MARKDOWN_LAPP)
$(MARKDOWN_LAPP): $(MKPACK) $(BUILD_DIR)/user/mdedit.elf src/packs/mdedit/manifest.json src/packs/mdedit/example.md \
                  $(call pack_locale_mo,mdedit)
	@mkdir -p $(dir $@)
	$(MKPACK) $@ src/packs/mdedit/manifest.json bin/mdedit=$(BUILD_DIR)/user/mdedit.elf \
	    share/mdedit/example.md=src/packs/mdedit/example.md \
	    $(call pack_locale,mdedit)
