/*
 * config.h for Links on LeptOS -- what its configure script would write,
 * by hand (configure cannot run here: it needs a shell, a native compiler
 * and test programs it can execute).
 *
 * Text mode only: no graphics drivers, no GPM mouse, no compression
 * libraries (miniz could do gzip later). HTTPS through lib/ossl, the
 * OpenSSL API over Mbed TLS. Each HAVE_ below is something newlib or our
 * POSIX layer (src/user/posix) really provides; a missing one makes Links
 * use its own fallback.
 *
 * Links sees LeptOS as a generic Unix (os_dep.h). What this Unix lacks is
 * said with Links' own switches, which os_dep.h only ever defines:
 *   NO_ASYNC_LOOKUP  name lookups wait (async ones run in a forked child)
 *   NO_FORK_ON_EXIT  no fork to finish writing files after exit
 *   NO_CTRL_Z        no job control (^Z does not suspend)
 * No HAVE_SYS_UN_H: no AF_UNIX socket, so each links is on its own (it
 * cannot hand a new window to an already running one).
 */

#ifndef LEPTOS_LINKS_CONFIG_H
#define LEPTOS_LINKS_CONFIG_H

#define PACKAGE "links"
#define VERSION "2.30"
#define DEBUGLEVEL 0

#define NO_ASYNC_LOOKUP
#define NO_FORK_ON_EXIT
#define NO_CTRL_Z
#define DISABLE_SMB         /* smbclient: a program we do not have */

/* UTF-8 terminals (configure's --enable-utf8): with LANG=hu_HU.UTF-8 and
   the like (applaunch sets it), Links writes its translated text and the
   pages in UTF-8, which the Terminal shows. Without it the text would be
   folded to 7-bit ASCII. Frames stay ASCII (+-|): TERM=ansi is a "dumb"
   terminal to Links, and the font has no box-drawing characters. */
#define ENABLE_UTF8 1

/* ---- the compiler and the machine ---- */
#define STDC_HEADERS 1
#define HAVE_STDLIB_H_X 1
#define HAVE_LONG_LONG 1
#define HAVE_VOLATILE 1
#define HAVE_RESTRICT 1
#define HAVE___RESTRICT 1
#define HAVE_ERRNO 1
#define HAVE_GCC_ASSEMBLER 1
#define HAVE___BUILTIN_ADD_OVERFLOW 1
#define HAVE___BUILTIN_CLZ 1
#define C_LITTLE_ENDIAN 1
#define SIZEOF_UNSIGNED 4
#define SIZEOF_UNSIGNED_LONG 8
#define SIZEOF_UNSIGNED_LONG_LONG 8
#define SIZEOF_UNSIGNED_SHORT 2
#define RETSIGTYPE void
#define TIME_WITH_SYS_TIME 1
#define HAVE_SOCKLEN_T 1
#define RENAME_OVER_EXISTING_FILES 1

/* ---- headers ---- */
#define HAVE_ARPA_INET_H 1
#define HAVE_DIRENT_H 1
#define HAVE_FCNTL_H 1
#define HAVE_GRP_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_LIMITS_H 1
#define HAVE_LOCALE_H 1
#define HAVE_MALLOC_H 1
#define HAVE_MATH_H 1
#define HAVE_POLL_H 1
#define HAVE_PWD_H 1
#define HAVE_SEARCH_H 1
#define HAVE_SETJMP_H 1
#define HAVE_STDARG_H 1
#define HAVE_STRING_H 1
#define HAVE_STRINGS_H 1
#define HAVE_SYS_IOCTL_H 1
#define HAVE_SYS_SELECT_H 1
#define HAVE_SYS_TIME_H 1
#define HAVE_SYS_WAIT_H 1
#define HAVE_TERMIOS_H 1
#define HAVE_TIME_H 1
#define HAVE_UNISTD_H 1
#define HAVE_UTIME_H 1

/* ---- functions ---- */
#define HAVE_CALLOC 1
#define HAVE_CFMAKERAW 1
#define HAVE_CHMOD 1
#define HAVE_CLOCK_GETTIME 1
#define HAVE_FREEADDRINFO 1
#define HAVE_GAI_STRERROR 1
#define HAVE_GETADDRINFO 1
#define HAVE_GETCWD 1
#define HAVE_GETGRGID 1
#define HAVE_GETHOSTBYNAME 1
#define HAVE_GETPID 1
#define HAVE_GETPWUID 1
#define HAVE_GETTIMEOFDAY 1
#define HAVE_GMTIME 1
#define HAVE_INET_NTOP 1
#define HAVE_INET_PTON 1
#define HAVE_MEMCHR 1
#define HAVE_MEMCMP 1
#define HAVE_MEMCPY 1
#define HAVE_MEMMEM 1
#define HAVE_MEMMOVE 1
#define HAVE_MEMSET 1
#define HAVE_MKTIME 1
#define HAVE_POLL 1
#define HAVE_RAISE 1         /* newlib: signals within the process */
#define HAVE_SELECT 1
#define HAVE_SNPRINTF 1
#define HAVE_STRCHR 1
#define HAVE_STRCMP 1
#define HAVE_STRCPY 1
#define HAVE_STRCSPN 1
#define HAVE_STRDUP 1
#define HAVE_STRERROR 1
#define HAVE_STRFTIME 1
#define HAVE_STRLEN 1
#define HAVE_STRNCMP 1
#define HAVE_STRNCPY 1
#define HAVE_STRNLEN 1
#define HAVE_STRRCHR 1
#define HAVE_STRSPN 1
#define HAVE_STRSTR 1
#define HAVE_STRTOD 1
#define HAVE_STRTOL 1
#define HAVE_STRTOLL 1
#define HAVE_STRTOUL 1
#define HAVE_SYSCONF 1
#define HAVE_UTIMES 1
#define HAVE_VPRINTF 1

/* ---- HTTPS: lib/ossl ---- */
#define HAVE_SSL 1
#define HAVE_OPENSSL 1
#define HAVE_OPENSSL_X509V3_H 1
#define HAVE_ASN1_STRING_TO_UTF8 1      /* gates certificate checking; not called with the two below */
#define HAVE_X509_CHECK_HOST 1
#define HAVE_X509_CHECK_IP 1
#define HAVE_SSL_GET1_PEER_CERTIFICATE 1
#define HAVE_OPENSSL_INIT_SSL 1
/* No HAVE_SSL_GET1_SESSION: no session reuse in lib/ossl. */

#endif
