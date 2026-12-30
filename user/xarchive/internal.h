#pragma once
#include "archive.h"

// Both archive readers use the same name checks, destination policy and selection semantics.
struct XaListing
{
    XaEntry *items;
    size_t count, capacity;
    bool grow;
    bool append(const XaEntry &entry);
};

struct XaSelection
{
    const XaOptions &options;
    size_t matches;
    bool includes(const char *path);
};

struct XaWriter
{
    void *state;
    bool (*add)(void *, const char *name, const char *path, uint64_t size);
    bool (*is_output)(void *, const char *path);
};

extern int xa_language;
bool is_safe_archive_name(const char *name);
bool valid_utf8(const char *text);
bool ensure_parent_directory(const char *path);
bool ensure_directory(const char *path);
bool make_output_path(char *out, size_t capacity, const char *destination, const char *entry_name);
bool absolute_path(char *out, size_t capacity, const char *path);
bool write_all(int fd, const void *data, size_t size);
bool read_all(int fd, void *data, size_t size);
void set_error(char *error, size_t error_size, const char *message);
bool xa_visit_sources(XaWriter *writer, const char *const *paths, size_t count, char *error, size_t error_size);
bool xa_is_split(const char *path);
int xa_read_extended(const char *path, const char *destination, XaListing *listing, XaSelection &selection,
                     char *error, size_t error_size);
int xa_create_extended(const char *path, int format, const char *const *paths, size_t count, const XaOptions &options,
                       char *error, size_t error_size);
