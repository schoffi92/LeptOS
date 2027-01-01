/*
 * simfs_win32.h: the PC's file calls simfs makes, on NTFS (Windows).
 *
 * simfs.c is written against POSIX (lstat, open, pread, symlink...); on
 * Windows this header gives the same names, made in simfs_win32.c of
 * Win32's own calls, for what NTFS cannot keep as POSIX does:
 *
 *   - Modes: in an alternate data stream of each file and folder,
 *     "<file>:leptos.mode" (four octal digits), which a rename takes along
 *     and a delete removes. A file without one: a folder 0755, a file in a
 *     folder called bin 0755, any other file 0644. The root's own modes
 *     come with it, in "<root>.modes" beside root.owners (mk/sim.mk):
 *     each is given to its file if that has none yet.
 *   - Symbolic links: a small file holding "!<leptos-symlink>\n" and the
 *     target, with the system attribute when simfs makes it (as Cygwin
 *     keeps them; mkroot.sh writes the root's so for Windows).
 *   - Names: what Windows refuses in one (" * : < > ? \ |) is kept as the
 *     private-use character U+F000 plus it, as WSL does; paths are
 *     \\?\ ones, so a name may end in a dot or a space, or be CON.
 *   - A file deleted or renamed over while open: files are opened sharing
 *     delete, and deleted with POSIX semantics, as on LeptOS.
 *
 * NTFS's names are not case-sensitive: "Notes" and "notes" are one file
 * here, two on LeptOS.
 *
 * Included by simfs.c after the C library's headers.
 */
#ifndef SIMFS_WIN32_H
#define SIMFS_WIN32_H

#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#ifndef S_IFLNK
#define S_IFLNK  0120000
#endif
#ifndef S_ISLNK
#define S_ISLNK(m) (((m) & S_IFMT) == S_IFLNK)
#endif
#define O_NOFOLLOW 0

struct nt_stat {
    uint64_t st_ino;
    uint32_t st_mode;
    uint32_t st_nlink;
    int64_t st_size;
    time_t st_atime, st_mtime, st_ctime;
};

struct nt_dirent {
    char d_name[1024];                  /* UTF-8 */
};
typedef struct nt_dir NT_DIR;

struct nt_statvfs {
    uint64_t f_frsize, f_blocks, f_bfree, f_bavail, f_files, f_ffree;
};

int nt_lstat(const char *path, struct nt_stat *st);
int nt_fstat(int fd, struct nt_stat *st);
int nt_open(const char *path, int flags, ...);
int nt_dup(int fd);
int nt_close(int fd);
ssize_t nt_pread(int fd, void *buf, size_t n, int64_t at);
ssize_t nt_pwrite(int fd, const void *buf, size_t n, int64_t at);
int nt_ftruncate(int fd, int64_t size);
int nt_chmod(const char *path, unsigned mode);
int nt_fchmod(int fd, unsigned mode);
int nt_set_mtime(const char *path, int64_t t);      /* seconds since 1970 */
int nt_mkdir(const char *path, unsigned mode);
int nt_rmdir(const char *path);
int nt_unlink(const char *path);
int nt_rename(const char *from, const char *to);
int nt_symlink(const char *target, const char *path);
ssize_t nt_readlink(const char *path, char *buf, size_t size);
NT_DIR *nt_opendir(const char *path);
struct nt_dirent *nt_readdir(NT_DIR *d);
int nt_closedir(NT_DIR *d);
int nt_statvfs(const char *path, struct nt_statvfs *v);
char *nt_realpath(const char *path, char *out);
char *nt_strsep(char **s, const char *delim);
void nt_import_modes(const char *owners_file);

/* simfs.c's names for them (MinGW's own macros for some, with 64-bit
   offsets, replaced). struct stat and stat() are one name in C: the
   macro makes both nt_stat's. */
#undef stat
#define stat      nt_stat
#undef lstat
#define lstat     nt_lstat
#undef fstat
#define fstat     nt_fstat
#undef open
#define open      nt_open
#undef dup
#define dup       nt_dup
#undef close
#define close     nt_close
#undef pread
#define pread     nt_pread
#undef pwrite
#define pwrite    nt_pwrite
#undef ftruncate
#define ftruncate nt_ftruncate
#undef chmod
#define chmod     nt_chmod
#undef fchmod
#define fchmod    nt_fchmod
#undef mkdir
#define mkdir     nt_mkdir
#undef rmdir
#define rmdir     nt_rmdir
#undef unlink
#define unlink    nt_unlink
#undef rename
#define rename    nt_rename
#undef symlink
#define symlink   nt_symlink
#undef readlink
#define readlink  nt_readlink
#undef DIR
#define DIR       NT_DIR
#undef dirent
#define dirent    nt_dirent
#undef opendir
#define opendir   nt_opendir
#undef readdir
#define readdir   nt_readdir
#undef closedir
#define closedir  nt_closedir
#undef statvfs
#define statvfs   nt_statvfs
#undef realpath
#define realpath  nt_realpath
#undef strsep
#define strsep    nt_strsep

#endif
