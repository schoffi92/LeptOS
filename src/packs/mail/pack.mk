# src/packs/mail/pack.mk - builds mail.lapp (included by the top Makefile).
#
# Mail (docs/mail.md): the program, its translations and the Liberation
# fonts, which HTML mail asks for as Arial, Times New Roman and Courier New.
# Documents and Spreadsheet have them too: each pack may be installed alone.
MAIL_LAPP  := $(BUILD_DIR)/mail.lapp
PACKS += $(MAIL_LAPP)
MAIL_FONTS := $(wildcard third_party/fonts/liberation/*.ttf)
$(MAIL_LAPP): $(MKPACK) $(BUILD_DIR)/user/mail.elf src/packs/mail/manifest.json $(MAIL_FONTS) \
              $(call pack_locale_mo,mail)
	@mkdir -p $(dir $@)
	$(MKPACK) $@ src/packs/mail/manifest.json bin/mail=$(BUILD_DIR)/user/mail.elf \
	    $(foreach f,$(MAIL_FONTS),share/font/$(notdir $(f))=$(f)) \
	    share/licenses/liberation.txt=third_party/fonts/liberation/LICENSE \
	    $(call pack_locale,mail)
