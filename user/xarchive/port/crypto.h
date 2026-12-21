#pragma once
// Only the primitives used by the archive formats. No networking or TLS state.
#define MBEDTLS_AES_C
#define MBEDTLS_SHA1_C
#define MBEDTLS_SHA256_C
#define MBEDTLS_MD_C
#define MBEDTLS_PKCS5_C
#define MBEDTLS_CIPHER_MODE_CBC
