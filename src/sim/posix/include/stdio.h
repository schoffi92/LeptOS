/*
 * stdio.h for LeptOS's programs in the simulator: replaces the host's.
 *
 * A program built on LeptOS's POSIX layer (src/sim/posix) gets its stdio
 * from src/sim/posix/lxstdio.c, on LeptOS's descriptors: its FILE is
 * lxstdio's, the same on Linux and on Windows, and its functions, like the
 * layer's, are renamed lx_* when built (mk/sim.mk). Formatting into memory
 * (snprintf, sscanf and the rest) stays the host C library's.
 *
 * The structure takes the name the host's other headers know FILE by
 * (glibc: struct _IO_FILE, MinGW: struct _iobuf), so that it is one type
 * wherever they mention it; its insides are lxstdio.c's.
 */
#ifndef SIM_LX_STDIO_H
#define SIM_LX_STDIO_H

#include <stdarg.h>
#include <stddef.h>
#include <sys/types.h>

#ifdef _WIN32
# define LX_FILE_TAG _iobuf
# ifndef _FILE_DEFINED
#  define _FILE_DEFINED
typedef struct _iobuf FILE;
# endif
#else
# define LX_FILE_TAG _IO_FILE
# ifndef __FILE_defined
#  define __FILE_defined 1
typedef struct _IO_FILE FILE;
# endif
#endif

typedef long long fpos_t;

#define EOF          (-1)
#define BUFSIZ       1024               /* newlib's, as on LeptOS */
#define FILENAME_MAX 1024
#define FOPEN_MAX    20
#define L_tmpnam     32
#define TMP_MAX      26
#define P_tmpdir     "/tmp"
#define _IOFBF       0
#define _IOLBF       1
#define _IONBF       2
#ifndef SEEK_SET
# define SEEK_SET    0
# define SEEK_CUR    1
# define SEEK_END    2
#endif

#define LX_PRINTF(f, a) __attribute__((format(gnu_printf, f, a)))
#define LX_SCANF(f, a)  __attribute__((format(gnu_scanf, f, a)))

extern FILE *stdin, *stdout, *stderr;
#define stdin  stdin
#define stdout stdout
#define stderr stderr

/* Streams (lxstdio.c) */
FILE *fopen(const char *path, const char *mode);
FILE *freopen(const char *path, const char *mode, FILE *f);
FILE *fdopen(int fd, const char *mode);
int fclose(FILE *f);
int fflush(FILE *f);
int setvbuf(FILE *f, char *buf, int mode, size_t size);
void setbuf(FILE *f, char *buf);
void setlinebuf(FILE *f);
size_t fread(void *p, size_t size, size_t n, FILE *f);
size_t fwrite(const void *p, size_t size, size_t n, FILE *f);
int fgetc(FILE *f);
int getc(FILE *f);
int getchar(void);
int getc_unlocked(FILE *f);
int getchar_unlocked(void);
int ungetc(int c, FILE *f);
char *fgets(char *s, int n, FILE *f);
ssize_t getline(char **line, size_t *cap, FILE *f);
ssize_t getdelim(char **line, size_t *cap, int delim, FILE *f);
int fputc(int c, FILE *f);
int putc(int c, FILE *f);
int putchar(int c);
int putc_unlocked(int c, FILE *f);
int putchar_unlocked(int c);
int fputs(const char *s, FILE *f);
int puts(const char *s);
int fprintf(FILE *f, const char *fmt, ...) LX_PRINTF(2, 3);
int printf(const char *fmt, ...) LX_PRINTF(1, 2);
int vfprintf(FILE *f, const char *fmt, va_list ap) LX_PRINTF(2, 0);
int vprintf(const char *fmt, va_list ap) LX_PRINTF(1, 0);
int dprintf(int fd, const char *fmt, ...) LX_PRINTF(2, 3);
int vdprintf(int fd, const char *fmt, va_list ap) LX_PRINTF(2, 0);
int fseek(FILE *f, long off, int whence);
int fseeko(FILE *f, off_t off, int whence);
long ftell(FILE *f);
off_t ftello(FILE *f);
void rewind(FILE *f);
int fgetpos(FILE *f, fpos_t *pos);
int fsetpos(FILE *f, const fpos_t *pos);
int feof(FILE *f);
int ferror(FILE *f);
void clearerr(FILE *f);
int fileno(FILE *f);
void flockfile(FILE *f);
int ftrylockfile(FILE *f);
void funlockfile(FILE *f);
void perror(const char *s);
FILE *tmpfile(void);
char *tmpnam(char *buf);
int remove(const char *path);

/* LeptOS's POSIX layer */
int rename(const char *from, const char *to);
FILE *popen(const char *cmd, const char *mode);
int pclose(FILE *f);

/* The host C library's: into memory. On Windows, MinGW's C99 ones (the
   C runtime's know neither %zu nor %lld). */
#ifdef _WIN32
# define snprintf  __mingw_snprintf
# define sprintf   __mingw_sprintf
# define vsnprintf __mingw_vsnprintf
# define vsprintf  __mingw_vsprintf
# define asprintf  __mingw_asprintf
# define vasprintf __mingw_vasprintf
# define sscanf    __mingw_sscanf
# define vsscanf   __mingw_vsscanf
/* (libvorbis's vorbisfile.h asks for these on Windows) */
# define fseeko64 fseeko
# define ftello64 ftello
#endif
int snprintf(char *s, size_t n, const char *fmt, ...) LX_PRINTF(3, 4);
int sprintf(char *s, const char *fmt, ...) LX_PRINTF(2, 3);
int vsnprintf(char *s, size_t n, const char *fmt, va_list ap) LX_PRINTF(3, 0);
int vsprintf(char *s, const char *fmt, va_list ap) LX_PRINTF(2, 0);
int asprintf(char **s, const char *fmt, ...) LX_PRINTF(2, 3);
int vasprintf(char **s, const char *fmt, va_list ap) LX_PRINTF(2, 0);
int sscanf(const char *s, const char *fmt, ...) LX_SCANF(2, 3);
int vsscanf(const char *s, const char *fmt, va_list ap) LX_SCANF(2, 0);

#endif
