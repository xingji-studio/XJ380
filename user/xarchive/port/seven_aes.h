#pragma once

// 7zAES framing for the XArchive build of libarchive. The archive library owns
// folder parsing, decompression and file CRCs. Mbed TLS owns SHA-256 and AES-CBC.
#include "archive_random_private.h"
#include <mbedtls/aes.h>
#include <mbedtls/sha256.h>
#include <mbedtls/platform_util.h>
#include <string.h>
#include <stdlib.h>

struct xa_seven_cipher
{
    mbedtls_aes_context ctx;
    unsigned char iv[16];
    unsigned char props[34];
    int active;
};

static void xa_seven_free(struct xa_seven_cipher *cipher)
{
    mbedtls_aes_free(&cipher->ctx);
    mbedtls_platform_zeroize(cipher, sizeof(*cipher));
}

static int xa_seven_init(struct xa_seven_cipher *cipher, const char *password,
                         const unsigned char *props, size_t length, int writing)
{
    if (!password || !*password) return -1;
    if (writing)
    {
        cipher->props[0] = 0xc0 | 19;
        cipher->props[1] = 0xff;
        if (archive_random(cipher->props + 2, 32) != 0) return -1;
        props = cipher->props;
        length = sizeof(cipher->props);
    }
    if (!props || !length) return -1;
    unsigned power = props[0] & 63;
    unsigned n = (props[0] & 0xc0) ? 2 : 1;
    if (length < n || power > 24) return -1;
    unsigned salt = n == 2 ? (props[0] >> 7) + (props[1] >> 4) : 0;
    unsigned iv = n == 2 ? ((props[0] >> 6) & 1) + (props[1] & 15) : 0;
    if (length != n + salt + iv) return -1;
    memcpy(cipher->iv, props + n + salt, iv);

    // The standard 7z password encoding is UTF-16LE without a terminating NUL.
    unsigned char block[16 + 512 + 8] = {0}, key[32] = {0};
    size_t used = salt;
    memcpy(block, props + n, salt);
    int ret = -1;
    const char *s = password;
    size_t left = strlen(s);
    while (left)
    {
        wchar_t value;
        int len = mbtowc(&value, s, left);
        if (len <= 0 || value < 0 || value > 0x10ffff || used + 4 > sizeof(block) - 8) goto end;
        unsigned cp = value;
        if (cp >= 0x10000)
        {
            cp -= 0x10000;
            unsigned high = 0xd800 + (cp >> 10);
            block[used++] = high;
            block[used++] = high >> 8;
            cp = 0xdc00 | (cp & 1023);
        }
        block[used++] = cp;
        block[used++] = cp >> 8;
        s += len;
        left -= len;
    }
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    ret = mbedtls_sha256_starts(&sha, 0);
    for (uint64_t i = 0; !ret && i < (1ULL << power); ++i)
    {
        memcpy(block + used, &i, 8); // XJ380 is little-endian.
        ret = mbedtls_sha256_update(&sha, block, used + 8);
    }
    if (!ret) ret = mbedtls_sha256_finish(&sha, key);
    mbedtls_sha256_free(&sha);
    mbedtls_aes_init(&cipher->ctx);
    if (!ret) ret = writing ? mbedtls_aes_setkey_enc(&cipher->ctx, key, 256) :
                              mbedtls_aes_setkey_dec(&cipher->ctx, key, 256);
    cipher->active = ret == 0;
end:
    mbedtls_platform_zeroize(key, sizeof(key));
    mbedtls_platform_zeroize(block, sizeof(block));
    return ret;
}
