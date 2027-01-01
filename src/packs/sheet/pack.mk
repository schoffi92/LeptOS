# src/packs/sheet/pack.mk - builds sheet.lapp (included by the top Makefile).
#
# Spreadsheet (docs/spreadsheet.md): the program, its translations and the
# two families nearly every spreadsheet asks for: Carlito (as wide as
# Calibri) and Liberation Sans (Arial). The Documents pack has them too:
# either pack may be installed without the other.
SHEET_LAPP  := $(BUILD_DIR)/sheet.lapp
PACKS += $(SHEET_LAPP)
SHEET_FONTS := $(wildcard third_party/fonts/carlito/*.ttf third_party/fonts/liberation/LiberationSans-*.ttf)
$(SHEET_LAPP): $(MKPACK) $(BUILD_DIR)/user/sheet.elf src/packs/sheet/manifest.json $(SHEET_FONTS) \
               $(call pack_locale_mo,sheet)
	@mkdir -p $(dir $@)
	$(MKPACK) $@ src/packs/sheet/manifest.json bin/sheet=$(BUILD_DIR)/user/sheet.elf \
	    $(foreach f,$(SHEET_FONTS),share/font/$(notdir $(f))=$(f)) \
	    share/licenses/liberation.txt=third_party/fonts/liberation/LICENSE \
	    share/licenses/carlito.txt=third_party/fonts/carlito/OFL.txt \
	    $(call pack_locale,sheet)
