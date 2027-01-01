# src/user/apps/sysupgrade/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# /sbin/sysupgrade: lib/disks.c (POSIX only) on lib/parttable, as the disks
# command, and lib/ratfs to look at a volume without mounting it.
APP_LIBS_sysupgrade := $(BUILD_DIR)/app/lib/disks.o $(BUILD_DIR)/app/lib/parttable/parttable.o \
                       $(BUILD_DIR)/app/lib/ratfs/ratfs_rd.o
# SHA-256 (lib/sha256.c) is in the signing library.
APP_LIBS_sysupgrade += $(MONO_LIB) $(SIGN_LIB)
$(BUILD_DIR)/app/apps/sysupgrade/%.o: APP_CFLAGS += $(MONO_CFLAGS)
