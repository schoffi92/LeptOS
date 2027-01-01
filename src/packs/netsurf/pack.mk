# src/packs/netsurf/pack.mk - builds netsurf.lapp (included by the top Makefile).
#
# An app as a pack: a native program that used to sit in /bin. The pack
# takes the stripped program (as /bin had it, from $(DP)) and its manifest.
#
# NetSurf: a graphical program with its own window. Its resources (the
# Messages the sub-make generates, style sheets, built-in pages) are in
# share/netsurf, where it looks for them (NETSURF_FB_RESPATH). German and
# French messages (and the German welcome page) are in share/netsurf/de
# and fr: NetSurf picks them by LANG, which applaunch sets.
NETSURF_LAPP := $(BUILD_DIR)/netsurf.lapp
PACKS += $(NETSURF_LAPP)
NS_RES       := third_party/netsurf/netsurf/resources
NS_MESSAGES  := $(BUILD_DIR)/user/app/lib/netsurf/gen/Messages
NS_PACKED    := default.css internal.css quirks.css adblock.css favicon.png netsurf.png SearchEngines \
                $(addprefix icons/,arrow-l.png content.png directory.png directory2.png hotlist-add.png \
                                   hotlist-rmv.png search.png)
NS_PAGES     := welcome.html credits.html licence.html
NS_LANGS     := de fr
NS_MESSAGES_LANG := $(foreach l,$(NS_LANGS),$(BUILD_DIR)/user/app/lib/netsurf/gen/$(l)/Messages)
$(NS_MESSAGES) $(NS_MESSAGES_LANG): user ;
$(NETSURF_LAPP): $(MKPACK) src/packs/netsurf/manifest.json $(DP)/netsurf $(NS_MESSAGES) $(NS_MESSAGES_LANG) \
                 $(addprefix $(NS_RES)/,$(NS_PACKED)) $(addprefix $(NS_RES)/en/,$(NS_PAGES)) \
                 $(NS_RES)/de/welcome.html \
                 third_party/netsurf/netsurf/COPYING $(LICENSE_DIR)/netsurf-libs.txt src/share/Desktop/NetSurf.desktop
	$(MKPACK) $@ src/packs/netsurf/manifest.json bin/netsurf=$(DP)/netsurf \
	    share/netsurf/Messages=$(NS_MESSAGES) \
	    $(foreach l,$(NS_LANGS),share/netsurf/$(l)/Messages=$(BUILD_DIR)/user/app/lib/netsurf/gen/$(l)/Messages) \
	    share/netsurf/de/welcome.html=$(NS_RES)/de/welcome.html \
	    $(foreach f,$(NS_PACKED),share/netsurf/$(f)=$(NS_RES)/$(f)) \
	    $(foreach f,$(NS_PAGES),share/netsurf/$(f)=$(NS_RES)/en/$(f)) \
	    share/netsurf/COPYING=third_party/netsurf/netsurf/COPYING \
	    share/netsurf/LIBRARIES.txt=$(LICENSE_DIR)/netsurf-libs.txt \
	    share/applications/NetSurf.desktop=src/share/Desktop/NetSurf.desktop
