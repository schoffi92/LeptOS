# src/user/apps/mkfs.ext2/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# The ext2 formatter (lib/ext2/ext2fmt.c), shared with the host tool mkext2
# and with diskinit. docs/ext2.md.
APP_LIBS_mkfs.ext2 := $(BUILD_DIR)/app/lib/ext2/ext2fmt.o
