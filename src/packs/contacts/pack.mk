# src/packs/contacts/pack.mk - builds contacts.lapp (included by the top Makefile).
#
# Contacts (docs/pim.md): the program and its translations.
CONTACTS_LAPP := $(BUILD_DIR)/contacts.lapp
PACKS += $(CONTACTS_LAPP)
$(CONTACTS_LAPP): $(MKPACK) $(BUILD_DIR)/user/contacts.elf src/packs/contacts/manifest.json $(call pack_locale_mo,contacts)
	@mkdir -p $(dir $@)
	$(MKPACK) $@ src/packs/contacts/manifest.json bin/contacts=$(BUILD_DIR)/user/contacts.elf \
	    $(call pack_locale,contacts)
