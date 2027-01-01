# src/user/mk/fatfs.mk (included by src/user/Makefile): FatFs R0.16
# (third_party/fatfs, unmodified) for the native programs that read and
# write FAT volumes: the fatfs server and mkfs.fat.
#
# LeptOS's side is lib/fatfs/: ffconf.h (the configuration; FatFs's ff.h
# includes "ffconf.h" and finds it on the include path, since the
# template is not copied), diskio.c (the disk layer over a block device,
# the clock) and compat/string.h (ff.c includes <string.h>; native
# programs have no C library, so it maps to lib/rat.h).
FATFS_DIR    := $(THIRD_PARTY)/fatfs
FATFS_CFLAGS := -Ilib/fatfs/compat -Ilib/fatfs -I$(FATFS_DIR)
FATFS_OBJS   := $(BUILD_DIR)/lib/fatfs/ff.o $(BUILD_DIR)/lib/fatfs/ffunicode.o \
                $(BUILD_DIR)/lib/fatfs/diskio.o
FATFS_DEPS   := lib/fatfs/ffconf.h lib/fatfs/fatfs_io.h lib/fatfs/compat/string.h \
                $(FATFS_DIR)/ff.h $(FATFS_DIR)/diskio.h mk/fatfs.mk

$(BUILD_DIR)/lib/fatfs/%.o: $(FATFS_DIR)/%.c $(FATFS_DEPS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(FATFS_CFLAGS) -c $< -o $@
$(BUILD_DIR)/lib/fatfs/diskio.o: lib/fatfs/diskio.c $(FATFS_DEPS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(FATFS_CFLAGS) -c $< -o $@

$(BUILD_DIR)/programs/fatfs/%.o $(BUILD_DIR)/programs/mkfs.fat/%.o: CFLAGS += $(FATFS_CFLAGS)
PROGRAM_LIBS_fatfs    := $(FATFS_OBJS)
PROGRAM_LIBS_mkfs.fat := $(FATFS_OBJS)
