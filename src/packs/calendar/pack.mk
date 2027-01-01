# src/packs/calendar/pack.mk - builds calendar.lapp (included by the top Makefile).
#
# Calendar (docs/pim.md): the program and its translations. Reminders are
# shown by /bin/pimd, which uses this pack's translations.
CALENDAR_LAPP := $(BUILD_DIR)/calendar.lapp
PACKS += $(CALENDAR_LAPP)
$(CALENDAR_LAPP): $(MKPACK) $(BUILD_DIR)/user/calendar.elf src/packs/calendar/manifest.json $(call pack_locale_mo,calendar)
	@mkdir -p $(dir $@)
	$(MKPACK) $@ src/packs/calendar/manifest.json bin/calendar=$(BUILD_DIR)/user/calendar.elf \
	    $(call pack_locale,calendar)
