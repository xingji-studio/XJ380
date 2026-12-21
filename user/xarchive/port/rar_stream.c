// Password-protected RAR input. Feed complete, CRC-checked headers and CBC
// payload blocks to the same libarchive readers used for ordinary RAR files.
#include <mbedtls/aes.h>
#include <mbedtls/pkcs5.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha1.h>
#include <mbedtls/sha256.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <zlib.h>

struct xa_rar
{
    const char *password;
    void *source;
    int (*read)(void *, void *, size_t);
    int version, headers, encrypted, failed;
    uint64_t remaining;
    mbedtls_aes_context data, header;
    uint8_t iv[16], header_iv[16], buffer[32768];
    uint8_t *record;
};

struct xa_rar *xa_rar_open(const char *password, void *source, int (*read)(void *, void *, size_t))
{
    struct xa_rar *r = calloc(1, sizeof(*r));
    if (!r) return NULL;
    r->password = password;
    r->source = source;
    r->read = read;
    mbedtls_aes_init(&r->data);
    mbedtls_aes_init(&r->header);
    return r;
}

void xa_rar_close(struct xa_rar *r)
{
    if (!r) return;
    mbedtls_aes_free(&r->data);
    mbedtls_aes_free(&r->header);
    free(r->record);
    mbedtls_platform_zeroize(r, sizeof(*r));
    free(r);
}

static uint32_t le32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static uint16_t le16(const uint8_t *p)
{
    return p[0] | (p[1] << 8);
}

static int rar3_key(const char *pass, const uint8_t *salt, mbedtls_aes_context *ctx, uint8_t *iv)
{
    unsigned char input[64], digest[20];
    size_t pos = 0, left = strlen(pass);
    int ret = -1;
    while (left)
    {
        wchar_t c;
        int n = mbtowc(&c, pass, left);
        if (n <= 0 || c > 65535 || pos + 13 > sizeof(input)) goto done;
        input[pos++] = c;
        input[pos++] = c >> 8;
        pass += n;
        left -= n;
    }
    memcpy(input + pos, salt, 8);
    pos += 8;
    mbedtls_sha1_context sha, snapshot;
    mbedtls_sha1_init(&sha);
    mbedtls_sha1_init(&snapshot);
    ret = mbedtls_sha1_starts(&sha);
    for (uint32_t i = 0; !ret && i < 0x40000; ++i)
    {
        memcpy(input + pos, &i, 3);
        ret = mbedtls_sha1_update(&sha, input, pos + 3);
        if (!ret && !(i & 0x3fff))
        {
            mbedtls_sha1_clone(&snapshot, &sha);
            ret = mbedtls_sha1_finish(&snapshot, digest);
            if (!ret) iv[i >> 14] = digest[19];
        }
    }
    if (!ret) ret = mbedtls_sha1_finish(&sha, digest);
    if (!ret)
    {
        for (unsigned i = 0; i < 16; ++i) input[i] = digest[i ^ 3];
        ret = mbedtls_aes_setkey_dec(ctx, input, 128);
    }
    mbedtls_sha1_free(&snapshot);
    mbedtls_sha1_free(&sha);
done:
    mbedtls_platform_zeroize(input, sizeof(input));
    mbedtls_platform_zeroize(digest, sizeof(digest));
    return ret;
}

static int rar3_header(struct xa_rar *r)
{
    uint8_t *h = r->buffer;
    size_t prefix = r->headers ? 16 : 7;
    if (r->headers)
    {
        uint8_t salt[8];
        if (r->read(r->source, salt, 8) || rar3_key(r->password, salt, &r->header, r->header_iv)) return -1;
    }
    if (r->read(r->source, h, prefix)) return -1;
    if (r->headers && mbedtls_aes_crypt_cbc(&r->header, MBEDTLS_AES_DECRYPT, 16, r->header_iv, h, h)) return -1;
    unsigned size = le16(h + 5), flags = le16(h + 3);
    if (size < 7) return -1;
    size_t packed = r->headers ? (size + 15) & ~15U : size;
    r->record = malloc(packed);
    if (!r->record) return -1;
    memcpy(r->record, h, prefix);
    h = r->record;
    if (packed > prefix)
    {
        if (r->read(r->source, h + prefix, packed - prefix)) return -1;
        if (r->headers && mbedtls_aes_crypt_cbc(&r->header, MBEDTLS_AES_DECRYPT, packed - prefix,
                                                r->header_iv, h + prefix, h + prefix)) return -1;
    }
    if ((uint16_t)crc32(0, h + 2, size - 2) != le16(h)) return -1;
    if (h[2] == 0x73 && (flags & 128))
    {
        r->headers = 1;
        h[3] &= ~128U; // Downstream receives decoded header records.
    }
    if (flags & 0x8000)
    {
        if (size < 11) return -1;
        r->remaining = le32(h + 7);
    }
    if (h[2] == 0x74 || h[2] == 0x7a)
    {
        unsigned prefix_size = (flags & 0x100) ? 40 : 32;
        if (size < prefix_size) return -1;
        if (prefix_size == 40) r->remaining |= (uint64_t)le32(h + 32) << 32;
        if (flags & 4)
        {
            unsigned salt = prefix_size + le16(h + 26);
            if (!(flags & 0x400) || salt + 8 > size || (r->remaining & 15) ||
                rar3_key(r->password, h + salt, &r->data, r->iv)) return -1;
            r->encrypted = 1;
        }
    }
    if (h[2] == 0x7b) r->version = 0;
    uint16_t check = crc32(0, h + 2, size - 2);
    memcpy(h, &check, 2);
    return size;
}

static int vint(const uint8_t **pos, const uint8_t *end, uint64_t *out)
{
    uint64_t result = 0;
    for (int shift = 0; shift < 64 && *pos < end; shift += 7)
    {
        unsigned byte = *(*pos)++;
        if (shift == 63 && byte > 1) return -1;
        result |= (uint64_t)(byte & 127) << shift;
        if (byte < 128) { *out = result; return 0; }
    }
    return -1;
}

// RAR 5 uses separate PBKDF2 round counts for the AES and checksum keys.
// Limit declared iteration counts before doing any work on untrusted input.
int xa_rar5_key(const char *password, const uint8_t *p, size_t n, int purpose, unsigned char *key)
{
    if (n < 19 || p[0] != 0 || (p[1] & ~3) || p[2] > 20 || !password) return -1;
    return mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, (const unsigned char *)password,
        strlen(password), p + 3, 16, (1U << p[2]) + 16 * purpose, 32, key);
}

int xa_rar5_auth(const unsigned char *key, uint8_t *data, size_t size)
{
    uint8_t mac[32];
    if (mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), key, 32, data, size, mac)) return -1;
    memset(data, 0, size);
    for (size_t i = 0; i < 32; ++i) data[i % size] ^= mac[i];
    return 0;
}

int xa_rar5_check(const char *password, const uint8_t *p, size_t n, size_t fixed)
{
    if (n < fixed) return -1;
    unsigned char key[32];
    int ret = 0;
    if (!ret && (p[1] & 1))
    {
        if (n < fixed + 12 || xa_rar5_key(password, p, n, 2, key)) ret = -1;
        else
        {
            for (int i = 8; i < 32; ++i) key[i % 8] ^= key[i];
            unsigned char digest[32];
            if (mbedtls_sha256(key, 8, digest, 0) || memcmp(key, p + fixed, 8) ||
                memcmp(digest, p + fixed + 8, 4)) ret = -1;
        }
    }
    mbedtls_platform_zeroize(key, sizeof(key));
    return ret;
}

static int rar5_cipher(struct xa_rar *r, const uint8_t *p, size_t n, int header)
{
    size_t fixed = header ? 19 : 35;
    if (n < fixed) return -1;
    unsigned char key[32] = {0};
    int ret = xa_rar5_key(r->password, p, n, 0, key);
    if (!ret) ret = mbedtls_aes_setkey_dec(header ? &r->header : &r->data, key, 256);
    if (!header) memcpy(r->iv, p + 19, 16);
    if (!ret && header) ret = xa_rar5_check(r->password, p, n, fixed);
    mbedtls_platform_zeroize(key, sizeof(key));
    return ret;
}

static int rar5_header(struct xa_rar *r)
{
    unsigned char *h = r->buffer;
    size_t prefix = r->headers ? 16 : 5;
    if (r->headers && r->read(r->source, r->header_iv, 16)) return -1;
    if (r->read(r->source, h, prefix)) return -1;
    if (r->headers && mbedtls_aes_crypt_cbc(&r->header, MBEDTLS_AES_DECRYPT, 16, r->header_iv, h, h)) return -1;
    while (!r->headers && (h[prefix - 1] & 128))
    {
        if (prefix >= 7 || r->read(r->source, h + prefix, 1)) return -1;
        ++prefix;
    }
    const uint8_t *p = h + 4;
    uint64_t size, type, flags, extra = 0;
    if (vint(&p, h + prefix, &size) || !size || size >= (1U << 21)) return -1;
    size_t start = p - h;
    size += start;
    size_t packed = r->headers ? (size + 15) & ~(size_t)15 : size;
    if (packed < prefix) return -1;
    r->record = malloc(packed);
    if (!r->record) return -1;
    memcpy(r->record, h, prefix);
    h = r->record;
    if (packed > prefix)
    {
        if (r->read(r->source, h + prefix, packed - prefix)) return -1;
        if (r->headers && mbedtls_aes_crypt_cbc(&r->header, MBEDTLS_AES_DECRYPT, packed - prefix,
                                                r->header_iv, h + prefix, h + prefix)) return -1;
    }
    p = h + start;
    const uint8_t *end = h + size;
    if (crc32(0, h + 4, size - 4) != le32(h) || vint(&p, end, &type) || vint(&p, end, &flags) ||
        ((flags & 1) && vint(&p, end, &extra)) || ((flags & 2) && vint(&p, end, &r->remaining)) ||
        extra > (uint64_t)(end - p)) return -1;
    if (type == 4)
    {
        if (r->headers || r->remaining || rar5_cipher(r, p, end - p, 1)) return -1;
        r->headers = 1;
        return 0;
    }
    if (type == 5) r->version = 0;
    if ((type == 2 || type == 3) && extra)
    {
        p = end - extra;
        while (p < end)
        {
            uint64_t n, id;
            if (vint(&p, end, &n) || !n || n > (uint64_t)(end - p)) return -1;
            const uint8_t *next = p + n;
            if (vint(&p, next, &id)) return -1;
            if (id == 1)
            {
                if ((r->remaining & 15) || r->encrypted || rar5_cipher(r, p, next - p, 0)) return -1;
                r->encrypted = 1;
            }
            p = next;
        }
    }
    return (int)size;
}

static ssize_t read_record(struct xa_rar *r, const void **out)
{
    free(r->record);
    r->record = NULL;
    *out = r->buffer;
    if (!r->version)
    {
        int ret = r->read(r->source, r->buffer, 7);
        if (ret) return ret == 1 ? 0 : -1;
        if (memcmp(r->buffer, "Rar!\x1a\x07", 6) || r->buffer[6] > 1) return -1;
        r->version = r->buffer[6] ? 5 : 3;
        if (r->version == 5 && (r->read(r->source, r->buffer + 7, 1) || r->buffer[7])) return -1;
        r->headers = 0;
        return r->version == 5 ? 8 : 7;
    }
    if (r->remaining)
    {
        size_t n = r->remaining < sizeof(r->buffer) ? r->remaining : sizeof(r->buffer);
        if (r->read(r->source, r->buffer, n)) return -1;
        if (r->encrypted && mbedtls_aes_crypt_cbc(&r->data, MBEDTLS_AES_DECRYPT, n, r->iv,
                                                 r->buffer, r->buffer)) return -1;
        r->remaining -= n;
        return (ssize_t)n;
    }
    r->encrypted = 0;
    int n = r->version == 5 ? rar5_header(r) : rar3_header(r);
    if (!n)
    {
        free(r->record);
        r->record = NULL;
        n = rar5_header(r);
    }
    *out = r->record;
    return n;
}

// A format parser can report EOF on an underlying callback failure. Preserve
// the error independently, including failures before the first file header.
ssize_t xa_rar_read(struct xa_rar *r, const void **out)
{
    if (r->failed) return -1;
    ssize_t result = read_record(r, out);
    if (result < 0) r->failed = 1;
    return result;
}

int xa_rar_failed(const struct xa_rar *r)
{
    return r && r->failed;
}
