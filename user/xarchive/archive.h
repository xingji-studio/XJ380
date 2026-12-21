#pragma once

#include <sys/types.h>
#include <stdint.h>

#define XA_PATH_MAX 1024
#define XA_ENTRY_NAME_MAX XA_PATH_MAX
#define XA_MAX_ENTRIES 2048
#define XA_ENTRY_LIMIT 131072
#define XA_NEED_PASSWORD (-2)

struct XaEntry
{
    char name[XA_ENTRY_NAME_MAX];
    uint64_t size;
    uint64_t packed_size;
    uint8_t is_dir;
    uint8_t encrypted;
};

enum XaFormat
{
    XA_FORMAT_UNKNOWN, XA_FORMAT_ZIP, XA_FORMAT_TAR, XA_FORMAT_7Z, XA_FORMAT_RAR, XA_FORMAT_ISO,
    XA_FORMAT_GZ, XA_FORMAT_BZ2, XA_FORMAT_XZ, XA_FORMAT_ZST,
    XA_FORMAT_TGZ, XA_FORMAT_TBZ, XA_FORMAT_TXZ, XA_FORMAT_TZST
};

struct XaOptions
{
    const char *password;
    uint64_t volume_size;
    bool encrypt_names;
    const char *const *selection;
    size_t selected;
    bool (*progress)(const char *name, uint64_t completed, uint64_t total);
};

int xa_detect_format(const char *path);
int xa_path_format(const char *path);
size_t xa_stem_length(const char *path);
bool xa_parse_volume(const char *text, uint64_t *bytes);
void xa_clear_password(char *password, size_t size);
int xa_list_archive(const char *path, XaEntry *entries, size_t capacity, size_t *count, char *error, size_t error_size);
int xa_load_entries(const char *path, XaEntry **entries, size_t *count, char *error, size_t error_size,
                    const XaOptions &options = {});
int xa_create_archive(const char *output, int format, const char *const *paths, size_t path_count,
                      char *error, size_t error_size, const XaOptions &options = {});
int xa_extract_archive(const char *archive, const char *destination, char *error, size_t error_size,
                       const XaOptions &options = {});
int xa_test_archive(const char *archive, char *error, size_t error_size, const XaOptions &options = {});

void xa_set_language(int language);
