/*
 * expat_config.h - what expat's configure would write for LeptOS
 * (src/user/mk/expat.mk). XML_GE and XML_DTD on, as in every distribution:
 * expat limits by itself what nested entities may grow to.
 */
#ifndef EXPAT_CONFIG_H
#define EXPAT_CONFIG_H 1

#define BYTEORDER 1234
#define HAVE_ARC4RANDOM_BUF 1           /* the hash salt: the kernel's random bytes */
#define HAVE_FCNTL_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_STDINT_H 1
#define HAVE_STDIO_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRINGS_H 1
#define HAVE_STRING_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_UNISTD_H 1
#define PACKAGE "expat"
#define PACKAGE_NAME "expat"
#define PACKAGE_STRING "expat 2.11.0"
#define PACKAGE_VERSION "2.11.0"
#define STDC_HEADERS 1
#define VERSION "2.11.0"
#define XML_CONTEXT_BYTES 1024
#define XML_DTD 1
#define XML_GE 1
#define XML_NS 1

#endif
