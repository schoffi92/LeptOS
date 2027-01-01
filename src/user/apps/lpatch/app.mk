# src/user/apps/lpatch/app.mk - this app's own build settings
# (included by src/user/Makefile, after the libraries).
#
# /sbin/lpatch: system patches (docs/patching.md). miniz reads the zip,
# cJSON the manifest; lib/minisig.c on Monocypher checks the signature.
APP_LIBS_lpatch := $(MONO_LIB) $(SIGN_LIB)
$(BUILD_DIR)/app/apps/lpatch/%.o: APP_CFLAGS += $(MONO_CFLAGS)
# The boot partition's grub.cfg (lib/install, as leptinstall writes it).
APP_LIBS_lpatch += $(BUILD_DIR)/app/lib/install/install.o $(BUILD_DIR)/app/lib/parttable/parttable.o
