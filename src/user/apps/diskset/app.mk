# src/user/apps/diskset/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# The Disks window: lib/disks.c (POSIX only) on lib/parttable, as the disks
# command. Its small forms beside diskset.ui (newpart, format) are compiled
# in too.
APP_LIBS_diskset := $(BUILD_DIR)/app/lib/disks.o $(BUILD_DIR)/app/lib/parttable/parttable.o
$(BUILD_DIR)/app/apps/diskset/diskset.o: $(BUILD_DIR)/apps/diskset/newpart_ui.c \
    $(BUILD_DIR)/apps/diskset/format_ui.c
