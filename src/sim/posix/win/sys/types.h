/*
 * <sys/types.h>: MinGW's, plus the POSIX types it leaves out with
 * NO_OLDNAMES, as LeptOS's newlib has them (64-bit off_t and ino_t).
 */
#ifndef LX_WIN_SYS_TYPES_H
#define LX_WIN_SYS_TYPES_H

#include_next <sys/types.h>
#include <stdint.h>

typedef long long off_t;
typedef int pid_t;
typedef unsigned int mode_t;
typedef unsigned int uid_t;
typedef unsigned int gid_t;
typedef int id_t;
typedef unsigned long long ino_t;
typedef unsigned int dev_t;
typedef unsigned int nlink_t;
typedef long long blkcnt_t;
typedef long blksize_t;
typedef unsigned long long fsblkcnt_t;
typedef unsigned long long fsfilcnt_t;
typedef long suseconds_t;
typedef long key_t;
typedef unsigned long long sigset_t;
typedef char *caddr_t;
typedef unsigned char u_char;
typedef unsigned short u_short;
typedef unsigned int u_int;
typedef unsigned long u_long;
typedef uint8_t u_int8_t;
typedef uint16_t u_int16_t;
typedef uint32_t u_int32_t;
typedef uint64_t u_int64_t;

#endif
