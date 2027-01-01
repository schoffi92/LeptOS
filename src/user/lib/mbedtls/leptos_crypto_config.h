/*
 * LeptOS's changes to TF-PSA-Crypto's default configuration
 * (tf-psa-crypto/include/psa/crypto_config.h), read right after it via
 * TF_PSA_CRYPTO_USER_CONFIG_FILE. Only what differs is here.
 */

/* Entropy: none of the built-in sources (Linux getrandom, /dev/urandom,
   BSD sysctl, Windows) exists here. Ours is the kernel's generator
   (SYS_GETRANDOM), handed over by mbedtls_platform_get_entropy() in
   lib/tls.c. */
#undef  MBEDTLS_PSA_BUILTIN_GET_ENTROPY
#define MBEDTLS_PSA_DRIVER_GET_ENTROPY

/* No keys kept in files between runs (PSA "internal trusted storage"):
   a TLS client makes its keys per connection. */
#undef  MBEDTLS_PSA_CRYPTO_STORAGE_C
#undef  MBEDTLS_PSA_ITS_FILE_C

/* mbedtls_ms_time(): its built-in version looks for a Unix-like system by
   compiler macros our cross compiler does not set. Ours is in lib/tls.c. */
#define MBEDTLS_PLATFORM_MS_TIME_ALT

/* (Threads stay off, as by default: LeptOS has none.) */
