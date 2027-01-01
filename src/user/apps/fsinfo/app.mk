# src/user/apps/fsinfo/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# /bin/fsinfo: lib/disks.c finds the volumes.
APP_LIBS_fsinfo := $(BUILD_DIR)/app/lib/disks.o $(BUILD_DIR)/app/lib/parttable/parttable.o
