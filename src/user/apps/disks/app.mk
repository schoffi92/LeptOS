# src/user/apps/disks/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# /bin/disks: lib/disks.c (POSIX only) on lib/parttable.
APP_LIBS_disks := $(BUILD_DIR)/app/lib/disks.o $(BUILD_DIR)/app/lib/parttable/parttable.o
