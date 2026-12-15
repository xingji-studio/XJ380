#include "metadata.h"
#include <stdlib.h>
#include <string.h>
// Decoder lives in the player process. No temporary image files or kernel image parsing.
#define XJ380_STBI_USERSPACE
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_SIMD
#define STBI_NO_THREAD_LOCALS
#define STBI_MAX_DIMENSIONS 4096
#ifndef INT_MAX
#define INT_MAX __INT_MAX__
#endif
#ifndef UINT_MAX
#define UINT_MAX (2U * INT_MAX + 1U)
#endif
// Charge temporary inflate and progressive JPEG allocations as well as final pixels.
namespace {
constexpr size_t budget = 48u * 1024 * 1024;
struct alignas(16) Block { size_t size; };
size_t used;
void *allocate_image(size_t size) {
    if (size > budget - used) return nullptr;
    Block *b = (Block *)malloc(sizeof(*b) + size);
    if (!b) return nullptr;
    b->size = size; used += size; return b + 1;
}
void release_image(void *p) {
    if (!p) return;
    Block *b = (Block *)p - 1; used -= b->size; free(b);
}
void *resize_image(void *p, size_t size) {
    if (!p) return allocate_image(size);
    Block *b = (Block *)p - 1;
    size_t old = b->size;
    if (size > budget - (used - old)) return nullptr;
    Block *fresh = (Block *)realloc(b, sizeof(*b) + size);
    if (!fresh) return nullptr;
    used = used - old + size; fresh->size = size; return fresh + 1;
}
}
#define STBI_MALLOC(n) allocate_image(n)
#define STBI_FREE(p) release_image(p)
#define STBI_REALLOC(p,n) resize_image(p,n)
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define fabs(x) __builtin_fabs((double)(x))
#include "../../graphics/image/stbi.h"
#undef fabs

bool song::thumbnail(const unsigned char *bytes, unsigned length, unsigned char *out)
{
    if (!bytes || length < 8 || length > 4u * 1024 * 1024) return false;
    if (memcmp(bytes, "\x89PNG\r\n\x1a\n", 8) && !(bytes[0]==255 && bytes[1]==216 && bytes[2]==255)) return false;
    int w=0, h=0, channels=0;
    if (!stbi_info_from_memory(bytes, length, &w, &h, &channels) || w < 1 || h < 1 ||
        w > 4096 || h > 4096 || (unsigned)w * (unsigned)h > 4u * 1024 * 1024) return false;
    unsigned char *pixels = stbi_load_from_memory(bytes, length, &w, &h, &channels, 4);
    if (!pixels) return false;
    int sw = w >= h ? cover_side : (unsigned)w * cover_side / h;
    int sh = h >= w ? cover_side : (unsigned)h * cover_side / w;
    if (!sw) sw=1;
    if (!sh) sh=1;
    int left = (cover_side-sw)/2, top=(cover_side-sh)/2;
    for (int y=0; y<(int)cover_side; ++y) for (int x=0; x<(int)cover_side; ++x) {
        unsigned char *d = out + (y * cover_side + x) * 4;
        d[0]=44; d[1]=66; d[2]=84; d[3]=255;
        if (x<left || x>=left+sw || y<top || y>=top+sh) continue;
        const unsigned char *s=pixels+4*(((y-top)*h/sh)*w+(x-left)*w/sw);
        for(int k=0;k<3;++k) d[k]=(s[k]*s[3]+d[k]*(255-s[3])+127)/255;
    }
    stbi_image_free(pixels);
    return true;
}
