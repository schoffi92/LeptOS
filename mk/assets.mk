# mk/assets.mk - the data files the drive carries: fonts, forms, sounds,
# icons and themes. Each sets DRIVE_<KIND>_ARGS, its part of the drive
# image (mk/drive.mk), as mkratfs's path:mode=source arguments.

# Installed fonts: font4x8 written out as .rfn files under /usr/share/font, so
# they can be listed and chosen at run time. mkfont runs on the build host.
FONT_DIR := $(BUILD_DIR)/fonts
FONTS    := $(FONT_DIR)/system.rfn $(FONT_DIR)/system-bold.rfn $(FONT_DIR)/DejaVuSansMono.rfn2
# TrueType fonts shipped as-is (DejaVu, Bitstream Vera licence: redistributable),
# plus one baked to a grayscale RFN2 at the 8x16 chrome/terminal cell, so the
# display and terminal get a ready proportional font without rasterising at run time.
TTF_FILES := third_party/dejavu/DejaVuSansMono.ttf third_party/dejavu/DejaVuSans.ttf \
             third_party/dejavu/DejaVuSans-Bold.ttf third_party/dejavu/DejaVuSerif.ttf third_party/dejavu/DejaVuSerif-Bold.ttf \
             third_party/dejavu/DejaVuSerif-Italic.ttf third_party/dejavu/DejaVuSerif-BoldItalic.ttf
DRIVE_FONT_ARGS := usr/share/font/system.rfn:0644=$(FONT_DIR)/system.rfn \
                   usr/share/font/system-bold.rfn:0644=$(FONT_DIR)/system-bold.rfn \
                   usr/share/font/DejaVuSansMono.rfn2:0644=$(FONT_DIR)/DejaVuSansMono.rfn2 \
                   usr/share/font/DejaVuSansMono.ttf:0644=third_party/dejavu/DejaVuSansMono.ttf \
                   usr/share/font/DejaVuSans.ttf:0644=third_party/dejavu/DejaVuSans.ttf \
                   usr/share/font/DejaVuSans-Bold.ttf:0644=third_party/dejavu/DejaVuSans-Bold.ttf \
                   usr/share/font/DejaVuSerif.ttf:0644=third_party/dejavu/DejaVuSerif.ttf \
                   usr/share/font/DejaVuSerif-Bold.ttf:0644=third_party/dejavu/DejaVuSerif-Bold.ttf \
                   usr/share/font/DejaVuSerif-Italic.ttf:0644=third_party/dejavu/DejaVuSerif-Italic.ttf \
                   usr/share/font/DejaVuSerif-BoldItalic.ttf:0644=third_party/dejavu/DejaVuSerif-BoldItalic.ttf

$(FONT_DIR)/system.rfn: $(MKFONT)
	@mkdir -p $(dir $@)
	$(MKFONT) $@ plain
$(FONT_DIR)/system-bold.rfn: $(MKFONT)
	@mkdir -p $(dir $@)
	$(MKFONT) $@ bold

$(FONT_DIR)/DejaVuSansMono.rfn2: $(MKTTF) third_party/dejavu/DejaVuSansMono.ttf
	@mkdir -p $(dir $@)
	$(MKTTF) third_party/dejavu/DejaVuSansMono.ttf 16 8 $@

# System forms (Qt Designer .ui files shown by /bin/formdlg) under /usr/share/forms.
FORM_SRC := $(wildcard src/forms/*.ui)
DRIVE_FORM_ARGS := $(foreach f,$(FORM_SRC),usr/share/forms/$(notdir $(f)):0644=$(f))

# Installed languages under /usr/share/system/lang: one <code>.txt each
# (name=, the language's own name), listed by Appearance's language box.
LANG_SRC := $(wildcard src/lang/*.txt)
DRIVE_LANG_ARGS := $(foreach f,$(LANG_SRC),usr/share/system/lang/$(notdir $(f)):0644=$(f))

# Time zones: /usr/share/zoneinfo/zones.txt, each zone's name and POSIX TZ
# rule, made from IANA's tzdata by tools/mkzones.sh (run by hand; the
# table is committed). /etc/timezone names the system's zone.
ZONE_SRC := src/zoneinfo/zones.txt
DRIVE_ZONE_ARGS := usr/share/zoneinfo/zones.txt:0644=$(ZONE_SRC)

# Hyphenation patterns under /usr/share/hyph, for libtextlayout
# (lib/textlayout/hyphen.c), with their licences.
HYPH_SRC := $(wildcard third_party/hyph-utf8/*.txt)
DRIVE_HYPH_ARGS := $(foreach f,$(HYPH_SRC),usr/share/hyph/$(notdir $(f)):0644=$(f)) \
                   usr/share/hyph/LICENSES.md:0644=third_party/hyph-utf8/README.md

# Sounds under /usr/share/sounds: the screenshot sound and test tones for the decoders.
SOUND_SRC := $(wildcard src/sounds/*)
DRIVE_SOUND_ARGS := $(foreach f,$(SOUND_SRC),usr/share/sounds/$(notdir $(f)):0644=$(f))

# Desktop icons: baked as 48x48 BMPs under /usr/share/icons, referenced by the
# .desktop files' Icon= lines. Each spec is name:RRGGBB:letter.
ICON_DIR := $(BUILD_DIR)/icons
ICON_SPECS := doom:B03030:D files:3F7FBF:F paint:8050C0:P appman:2E9E8F:A \
              trash:707880:T clock:E0A020:C settings:5A6B7A:S input:4A6FA5:I display:2F7F8F:D home:3FA060:H temp:C0902F:T \
              mdedit:3F6FB0:M docview:35608F:D sheet:2E8B57:S mail:C2703D:@ calendar:B8433F:C contacts:3F7F8F:C printers:4F6F8F:P calc:2E7D46:= epubreader:8A4B9E:E edit:4A6A2E:W monitor:B8503F:M leptgp:C0392B:L \
              greet:5E8F3E:G sysmon:3A5A70:S play:B0407A:P tests:6A6A6A:T links:2F6F9F:L netsurf:3C8D5A:N \
              sdldemo:1F7F9F:S install:B5651D:I gears:B87333:G video:2B4C7E:V jukebox:7A3FA0:J \
              imageview:2F8F6F:I archives:9C6B30:Z appearance:B0507F:A sound:3F8FBF:S network:2F7FA0:N \
              datetime:C07A2F:T users:5F7F3F:U disks:7A6A5A:D update:4F5FA0:U gamepad:6A4FA0:G \
              games:3F8F5F:G hwreport:5A5F6A:H services:4F6F5F:S firewall:A0402F:F devkit:3A6F8F:D software:2F6FB5:+
ICON_NAMES := $(foreach s,$(ICON_SPECS),$(word 1,$(subst :, ,$(s))))
ICONS      := $(foreach n,$(ICON_NAMES),$(ICON_DIR)/$(n).bmp)
DRIVE_ICON_ARGS := $(foreach n,$(ICON_NAMES),usr/share/icons/$(n).bmp:0644=$(ICON_DIR)/$(n).bmp)

# One recipe per icon, picking the matching spec's colour and letter.
$(ICON_DIR)/%.bmp: $(MKICON)
	@mkdir -p $(ICON_DIR)
	$(MKICON) $@ $(word 2,$(subst :, ,$(filter $*:%,$(ICON_SPECS)))) \
	             $(word 3,$(subst :, ,$(filter $*:%,$(ICON_SPECS))))

# Themes: src/themes/<codename>/ (theme.ini + icons/*.bmp), each packed by
# mktheme into one read-only file, /usr/share/theme/<codename>.theme.
THEME_NAMES := $(notdir $(patsubst %/,%,$(dir $(wildcard src/themes/*/theme.ini))))
THEME_DIR_B := $(BUILD_DIR)/themes
THEMES      := $(foreach n,$(THEME_NAMES),$(THEME_DIR_B)/$(n).theme)
THEME_SRC   := $(wildcard src/themes/*/theme.ini src/themes/*/icons/*.bmp)
DRIVE_THEME_ARGS := $(foreach n,$(THEME_NAMES),usr/share/theme/$(n).theme:0644=$(THEME_DIR_B)/$(n).theme)

$(THEME_DIR_B)/%.theme: $(MKTHEME) $(THEME_SRC)
	@mkdir -p $(dir $@)
	$(MKTHEME) src/themes/$* $@
