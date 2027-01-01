# src/packs/links/pack.mk - builds links.lapp (included by the top Makefile).
#
# An app as a pack: a native program that used to sit in /bin. The pack
# takes the stripped program (as /bin had it, from $(DP)) and its manifest.
#
# Links: a text-mode program, so its manifest says "terminal": true and
# applaunch opens it in a Terminal window. From a shell, `links` finds it
# by name like any pack's program.
LINKS_LAPP := $(BUILD_DIR)/links.lapp
PACKS += $(LINKS_LAPP)
$(LINKS_LAPP): $(MKPACK) src/packs/links/manifest.json $(DP)/links src/packs/links/start.html \
               third_party/links/COPYING src/share/Desktop/Links.desktop
	$(MKPACK) $@ src/packs/links/manifest.json bin/links=$(DP)/links \
	    share/links/start.html=src/packs/links/start.html \
	    share/links/COPYING=third_party/links/COPYING \
	    share/applications/Links.desktop=src/share/Desktop/Links.desktop
