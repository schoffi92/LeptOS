# src/packs/docview/pack.mk - builds docview.lapp (included by the top Makefile).
#
# Documents, the DOCX and ODT viewer (docs/office.md): the program, its
# translations and the fonts such documents ask for by name: Liberation
# (as wide as Arial, Times New Roman, Courier New), Carlito (Calibri) and
# Caladea (Cambria). libtextlayout.so finds them in the pack's share/font.
DOCVIEW_LAPP  := $(BUILD_DIR)/docview.lapp
PACKS += $(DOCVIEW_LAPP)
DOCVIEW_FONTS := $(wildcard third_party/fonts/*/*.ttf)
$(DOCVIEW_LAPP): $(MKPACK) $(BUILD_DIR)/user/docview.elf src/packs/docview/manifest.json $(DOCVIEW_FONTS) \
                 $(call pack_locale_mo,docview)
	@mkdir -p $(dir $@)
	$(MKPACK) $@ src/packs/docview/manifest.json bin/docview=$(BUILD_DIR)/user/docview.elf \
	    $(foreach f,$(DOCVIEW_FONTS),share/font/$(notdir $(f))=$(f)) \
	    share/licenses/liberation.txt=third_party/fonts/liberation/LICENSE \
	    share/licenses/carlito.txt=third_party/fonts/carlito/OFL.txt \
	    share/licenses/caladea.txt=third_party/fonts/caladea/OFL.txt \
	    $(call pack_locale,docview)
