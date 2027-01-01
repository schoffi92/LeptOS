/*
 * LeptOS's changes to Mbed TLS's default configuration
 * (include/mbedtls/mbedtls_config.h), read right after it via
 * MBEDTLS_USER_CONFIG_FILE. Only what differs is here.
 */

/* Sockets: lib/tls.c gives mbedtls its own send/receive functions on top
   of our sockets, so its net_sockets.c (select, fcntl ...) is not needed. */
#undef MBEDTLS_NET_C

/* DTLS (TLS over UDP) and the timers only it needs: not used. */
#undef MBEDTLS_TIMING_C
#undef MBEDTLS_SSL_PROTO_DTLS
#undef MBEDTLS_SSL_DTLS_ANTI_REPLAY
#undef MBEDTLS_SSL_DTLS_HELLO_VERIFY
#undef MBEDTLS_SSL_DTLS_CLIENT_PORT_REUSE
#undef MBEDTLS_SSL_DTLS_CONNECTION_ID
#undef MBEDTLS_SSL_DTLS_SRTP
#undef MBEDTLS_SSL_COOKIE_C
