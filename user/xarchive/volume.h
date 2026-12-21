#pragma once

#include "archive.h"

// A seekable view of numbered parts. Only one descriptor is held at a time.
struct XaVolumes
{
    enum Kind { SINGLE, NUMBERED, RAR_PART, RAR_OLD, ZIP_DISK };
    Kind kind;
    char base[XA_PATH_MAX];
    size_t width;
    unsigned count, active;
    int fd;
    uint64_t *offsets;
    uint64_t position, size, limit;
    unsigned char buffer[32768];
    uint64_t directory_start;
    unsigned char *directory;
    bool load_zip_directory();
    bool read_range(uint64_t start, void *out, size_t length);

    bool name(unsigned part, char *out) const;
    bool open_input(const char *path, char *error, size_t capacity);
    bool open_output(const char *path, uint64_t volume_size);
    bool next_output();
    bool owns(const char *path) const;
    bool write_data(const void *bytes, size_t length);
    ssize_t read_data(void *bytes, size_t length);
    bool close_files(bool discard);
};
