# src/packs/play/pack.mk - builds play.lapp (included by the top Makefile).
#
# An app as a pack: a native program that used to sit in /bin. The pack
# takes the stripped program (as /bin had it, from $(DP)) and its manifest.
# A command-line pack: the shell finds it under its own name (`play`
# runs /apps/play/bin/play, see posix_spawnp).
PLAY_LAPP := $(BUILD_DIR)/play.lapp
PACKS += $(PLAY_LAPP)
$(PLAY_LAPP): $(MKPACK) src/packs/play/manifest.json $(DP)/play
	$(MKPACK) $@ src/packs/play/manifest.json bin/play=$(DP)/play
