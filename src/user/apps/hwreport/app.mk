# src/user/apps/hwreport/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# /sbin/hwreport: lib/disks.c finds the USB stick to write to.
APP_LIBS_hwreport := $(BUILD_DIR)/app/lib/disks.o $(BUILD_DIR)/app/lib/parttable/parttable.o
