# src/packs/sysmon/pack.mk - builds sysmon.lapp (included by the top Makefile).
#
# An app as a pack: a native program that used to sit in /bin. The pack
# takes the stripped program (as /bin had it, from $(DP)) and its manifest.
# A command-line pack: the shell finds it under its own name (`sysmon`
# runs /apps/sysmon/bin/sysmon, see posix_spawnp).
SYSMON_LAPP := $(BUILD_DIR)/sysmon.lapp
PACKS += $(SYSMON_LAPP)
$(SYSMON_LAPP): $(MKPACK) src/packs/sysmon/manifest.json $(DP)/sysmon
	$(MKPACK) $@ src/packs/sysmon/manifest.json bin/sysmon=$(DP)/sysmon
