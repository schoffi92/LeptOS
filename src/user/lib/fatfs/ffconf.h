/*
 * FatFs configuration for LeptOS (third_party/fatfs, R0.16). Every option
 * of FatFs's own template ffconf.h, with the values LeptOS uses; the
 * template explains each.
 */

#define FFCONF_DEF	80386	/* the revision this file is for (R0.16) */

/* Functions */
#define FF_FS_READONLY	0	/* writing too */
#define FF_FS_MINIMIZE	0	/* the whole API */
#define FF_USE_FIND		0
#define FF_USE_MKFS		1	/* f_mkfs: mkfs.fat */
#define FF_USE_FASTSEEK	0
#define FF_USE_EXPAND	0
#define FF_USE_CHMOD	1	/* f_chmod (the read-only attribute), f_utime */
#define FF_USE_LABEL	1	/* f_getlabel (the mount point), f_setlabel */
#define FF_USE_FORWARD	0
#define FF_USE_STRFUNC	0
#define FF_PRINT_LLI	0
#define FF_PRINT_FLOAT	0
#define FF_STRF_ENCODE	0

/* Names: long file names in UTF-8, as LeptOS's paths are. The short (8.3)
   names use code page 437, the one most volumes are written with. */
#define FF_CODE_PAGE	437
#define FF_USE_LFN		1	/* a static buffer: the server is one thread */
#define FF_MAX_LFN		255
#define FF_LFN_UNICODE	2	/* UTF-8 */
#define FF_LFN_BUF		255
#define FF_SFN_BUF		12
#define FF_FS_RPATH		0	/* the server resolves "." and ".." itself */
#define FF_PATH_DEPTH	10

/* Drives: one volume per process (one block device). */
#define FF_VOLUMES		1
#define FF_STR_VOLUME_ID	0
#define FF_VOLUME_STRS		"RAM","NAND","CF","SD","SD2","USB","USB2","USB3"
#define FF_MULTI_PARTITION	0	/* a disk with a table: its first FAT partition */

/* Sectors: block devices have 512-byte blocks, but a volume made on a
   4096-byte-sector device says so in its boot sector, and FatFs takes the
   sector size from the disk layer (diskio.c reads the boot sector). */
#define FF_MIN_SS		512
#define FF_MAX_SS		4096
#define FF_LBA64		1	/* exFAT past 2 TiB, GPT disks */
#define FF_MIN_GPT		0x10000000
#define FF_USE_TRIM		0

/* System */
#define FF_FS_TINY		1	/* files share the volume's sector buffer: small FIL objects */
#define FF_FS_EXFAT		1	/* exFAT: big SD cards and sticks */
#define FF_FS_NORTC		0	/* get_fattime (diskio.c): the clock, local time */
#define FF_NORTC_MON	1
#define FF_NORTC_MDAY	1
#define FF_NORTC_YEAR	2027
#define FF_FS_CRTIME	0
#define FF_FS_NOFSINFO	0	/* trust FSInfo's free count when it looks right */
#define FF_FS_LOCK		0	/* the server keeps its own handles */
#define FF_FS_REENTRANT	0
#define FF_FS_TIMEOUT	1000
