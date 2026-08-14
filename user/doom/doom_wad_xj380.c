#include <stdint.h>
#include <string.h>

#include <xapi.h>

#include "w_file.h"
#include "z_zone.h"

typedef struct xj380_wad_file
{
    wad_file_t wad;
    XFILE     *file;
} xj380_wad_file;

extern wad_file_class_t stdc_wad_file;

static wad_file_t *W_XJ380_OpenFile(char *path)
{
    XFILE *file = xapi_OpenFile(path);
    if (file == NULL || file->buffer == NULL || file->length > 0xffffffffU) return NULL;

    xj380_wad_file *result = (xj380_wad_file *)Z_Malloc(sizeof(xj380_wad_file), PU_STATIC, NULL);
    result->wad.file_class = &stdc_wad_file;
    result->wad.mapped     = (byte *)file->buffer;
    result->wad.length     = (unsigned int)file->length;
    result->file           = file;
    return &result->wad;
}

static void W_XJ380_CloseFile(wad_file_t *wad)
{
    // xapi_CloseFile writes the mapped buffer back to disk.  IWAD mappings
    // are immutable for this port, so retain the mapping until process exit.
    Z_Free(wad);
}

static size_t W_XJ380_Read(wad_file_t *wad, unsigned int offset, void *buffer, size_t buffer_len)
{
    if (offset >= wad->length) return 0;

    size_t available = (size_t)wad->length - offset;
    if (buffer_len > available) buffer_len = available;
    memcpy(buffer, wad->mapped + offset, buffer_len);
    return buffer_len;
}

wad_file_class_t stdc_wad_file = {
    W_XJ380_OpenFile,
    W_XJ380_CloseFile,
    W_XJ380_Read,
};
