/*
 * <unistd.h>: the calls of LeptOS's POSIX layer (src/user/posix), not
 * MinGW's io.h and process.h; getopt is MinGW's.
 */
#ifndef LX_WIN_UNISTD_H
#define LX_WIN_UNISTD_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <getopt.h>

#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2

#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif

#define F_OK 0
#define X_OK 1
#define W_OK 2
#define R_OK 4

#define _SC_PAGESIZE         8
#define _SC_PAGE_SIZE        _SC_PAGESIZE
#define _SC_CLK_TCK          2
#define _SC_OPEN_MAX         4
#define _SC_NPROCESSORS_CONF 9
#define _SC_NPROCESSORS_ONLN 10
#define _SC_PHYS_PAGES       11
#define _SC_HOST_NAME_MAX    65
#define _SC_LOGIN_NAME_MAX   52
#define _SC_ARG_MAX          0
#define _SC_LINE_MAX         68
#define _SC_GETPW_R_SIZE_MAX 51
#define _SC_GETGR_R_SIZE_MAX 50
/* POSIX.1-1990's (glibc's numbers where they are free here). */
#define _SC_CHILD_MAX        1
#define _SC_NGROUPS_MAX      3
#define _SC_STREAM_MAX       5
#define _SC_TZNAME_MAX       6
#define _SC_JOB_CONTROL      7
#define _SC_SAVED_IDS        12
#define _SC_VERSION          29

#define _POSIX_VERSION 200809L

#include <stdlib.h>                     /* environ */

int access(const char *path, int mode);
int chdir(const char *path);
int chown(const char *path, uid_t owner, gid_t group);
int lchown(const char *path, uid_t owner, gid_t group);
int close(int fd);
int dup(int fd);
int dup2(int fd, int to);
int execl(const char *path, const char *arg, ...);
int execlp(const char *file, const char *arg, ...);
int execv(const char *path, char *const argv[]);
int execve(const char *path, char *const argv[], char *const envp[]);
int execvp(const char *file, char *const argv[]);
__attribute__((noreturn)) void _exit(int code);
int fork(void);
int fsync(int fd);
int fdatasync(int fd);
int ftruncate(int fd, off_t length);
int truncate(const char *path, off_t length);
char *getcwd(char *buf, size_t size);
gid_t getegid(void);
uid_t geteuid(void);
gid_t getgid(void);
uid_t getuid(void);
int getentropy(void *buf, size_t len);
char *getlogin(void);
pid_t getpgid(pid_t pid);
pid_t getpgrp(void);
pid_t getpid(void);
pid_t getppid(void);
pid_t getsid(pid_t pid);
pid_t tcgetpgrp(int fd);
int tcsetpgrp(int fd, pid_t pgrp);
pid_t tcgetsid(int fd);
int isatty(int fd);
int issetugid(void);
int link(const char *old, const char *new);
off_t lseek(int fd, off_t offset, int whence);
int pipe(int fd[2]);
ssize_t pread(int fd, void *buf, size_t count, off_t offset);
ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset);
ssize_t read(int fd, void *buf, size_t count);
ssize_t write(int fd, const void *buf, size_t count);
ssize_t readlink(const char *path, char *buf, size_t size);
int rmdir(const char *path);
void *sbrk(ptrdiff_t increment);
int setgid(gid_t gid);
int setuid(uid_t uid);
unsigned int sleep(unsigned int seconds);
int symlink(const char *target, const char *linkpath);
long sysconf(int name);
int unlink(const char *path);
int usleep(useconds_t microseconds);

#endif
