#ifndef _PAGE_H
#define _PAGE_H

#include "../../include/include.h"

typedef unsigned char bitstr_t;

/* byte of the bitstring bit is in */
#define _bit_byte(bit) \
    ((bit) >> 3)

/* set bits start ... stop in bitstring */
#define bit_nset(name, start, stop) do { \
    bitstr_t *_name = (name); \
    long _start = (start), _stop = (stop); \
    long _startbyte = _bit_byte(_start); \
    long _stopbyte = _bit_byte(_stop); \
    if (_startbyte == _stopbyte) { \
        _name[_startbyte] |= ((0xff << (_start&0x7)) & \
                (0xff >> (7 - (_stop&0x7)))); \
    } else { \
        _name[_startbyte] |= 0xff << ((_start)&0x7); \
        while (++_startbyte < _stopbyte) \
        _name[_startbyte] = 0xff; \
        _name[_stopbyte] |= 0xff >> (7 - (_stop&0x7)); \
    } \
} while (0)

/* bytes in a bitstring of nbits bits */
#define bitstr_size(nbits) \
    (((nbits) + 7) >> 3)

/* mask for the bit within its byte */
#define _bit_mask(bit) \
    (1 << ((bit)&0x7))

/* is bit N of bitstring name set? */
#define bit_test(name, bit) \
    ((name)[_bit_byte(bit)] & _bit_mask(bit))

/* clear bit N of bitstring name */
#define bit_clear(name, bit) \
    ((name)[_bit_byte(bit)] &= ~_bit_mask(bit))

#define byte_page_size(nbytes) \
    (((nbytes) + (PAGE_SIZE - 1)) / PAGE_SIZE)

typedef struct
{
    UINT32 Type;
    EFI_PHYSICAL_ADDRESS PhysicalStart;
    EFI_VIRTUAL_ADDRESS VirtualStart;
    UINT64 NumberOfPages;
    UINT64 Attribute;
} __attribute__((__aligned__(16))) EfiMemoryDesc;

struct bitmap_t {
    bitmap_t *prev;
    uint64_t bit_count;
};

class PageAlloc
{
public:
    PageAlloc();
    void init(bitmap_t *bitmap);

    uint64_t alloc_pages(size_t page_count);
    void free_pages(uint64_t addr, size_t page_count);
private:
    bitmap_t *bitmap;
    void free_page(uint64_t addr);
};

extern PageAlloc PAGE_ALLOC;

#endif
