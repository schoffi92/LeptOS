/*
 * curl_config.h for libcurl on LeptOS -- what curl's configure would write,
 * by hand (it cannot run here). Started from configure's answers on Linux
 * for the same feature set, less what LeptOS does not have.
 *
 * libcurl is here for NetSurf: http and https only (plus IPFS URLs, which
 * are http underneath), TLS by Mbed TLS 4 (curl's own backend), the CA list
 * of the system. No threads, so names are looked up by the blocking
 * resolver; zlib inflates gzip and deflate responses; no HTTP/2, IPv6,
 * Unix sockets, NTLM or Kerberos.
 */

#ifndef LEPTOS_CURL_CONFIG_H
#define LEPTOS_CURL_CONFIG_H

#define CURL_OS "x86_64-pc-leptos"
#define PACKAGE "curl"
#define PACKAGE_NAME "curl"
#define VERSION "8.24.0"

/* ---- what is left out ---- */
#define CURL_DISABLE_AWS 1
#define CURL_DISABLE_DICT 1
#define CURL_DISABLE_FILE 1          /* NetSurf reads files itself */
#define CURL_DISABLE_FTP 1
#define CURL_DISABLE_GOPHER 1
#define CURL_DISABLE_HSTS 1
#define CURL_DISABLE_HTTPSIG 1
#define CURL_DISABLE_IMAP 1
#define CURL_DISABLE_KERBEROS_AUTH 1
#define CURL_DISABLE_LDAP 1
#define CURL_DISABLE_LDAPS 1
#define CURL_DISABLE_MQTT 1
#define CURL_DISABLE_NEGOTIATE_AUTH 1
#define CURL_DISABLE_NTLM 1
#define CURL_DISABLE_POP3 1
#define CURL_DISABLE_RTSP 1
#define CURL_DISABLE_SMB 1
#define CURL_DISABLE_SMTP 1
#define CURL_DISABLE_TELNET 1
#define CURL_DISABLE_TFTP 1
#define CURL_DISABLE_WEBSOCKETS 1

/* ---- TLS: Mbed TLS 4, the system's authorities ---- */
#define USE_MBEDTLS 1
#define CURL_CA_BUNDLE "/etc/ssl/certs/ca-certificates.crt"

/* ---- compression: zlib (third_party/zlib), for Content-Encoding ---- */
#define CURL_HAVE_ZLIB 1             /* (curl 8's name; older ones said HAVE_LIBZ) */

/* ---- the machine ---- */
#define SIZEOF_CURL_OFF_T 8
#define SIZEOF_CURL_SOCKET_T 4
#define SIZEOF_INT 4
#define SIZEOF_LONG 8
#define SIZEOF_OFF_T 8
#define SIZEOF_SIZE_T 8
#define SIZEOF_TIME_T 8
#define STDC_HEADERS 1
#define HAVE_BOOL_T 1
#define HAVE_STDBOOL_H 1
#define HAVE_STDINT_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_STRUCT_TIMEVAL 1
#define HAVE_SUSECONDS_T 1
#define HAVE_SA_FAMILY_T 1
#define HAVE_STRUCT_SOCKADDR_STORAGE 1
#define GETHOSTNAME_TYPE_ARG2 size_t

/* ---- headers ---- */
#define HAVE_ARPA_INET_H 1
#define HAVE_DIRENT_H 1
#define HAVE_FCNTL_H 1
#define HAVE_LOCALE_H 1
#define HAVE_NETDB_H 1
#define HAVE_NETINET_IN_H 1
#define HAVE_NETINET_TCP_H 1
#define HAVE_POLL_H 1
#define HAVE_PWD_H 1
#define HAVE_STDIO_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRINGS_H 1
#define HAVE_STRING_H 1
#define HAVE_SYS_IOCTL_H 1
#define HAVE_SYS_SELECT_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_UNISTD_H 1

/* ---- functions ---- */
#define HAVE_CLOCK_GETTIME_MONOTONIC 1
#define HAVE_FCNTL 1
#define HAVE_FCNTL_O_NONBLOCK 1
#define HAVE_FREEADDRINFO 1
#define HAVE_GETADDRINFO 1
#define HAVE_GETEUID 1
#define HAVE_GETPEERNAME 1
#define HAVE_GETPPID 1
#define HAVE_GETPWUID 1
#define HAVE_GETSOCKNAME 1
#define HAVE_GETTIMEOFDAY 1
#define HAVE_GMTIME_R 1
#define HAVE_LOCALTIME_R 1
#define HAVE_OPENDIR 1
#define HAVE_PIPE 1                  /* in-process: the multi handle's wake-up */
#define HAVE_POLL 1
#define HAVE_REALPATH 1
#define HAVE_RECV 1
#define HAVE_SEND 1
#define HAVE_SOCKET 1
#define HAVE_STRCASECMP 1

#endif
