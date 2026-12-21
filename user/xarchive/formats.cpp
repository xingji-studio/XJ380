#include "internal.h"
#include "volume.h"
#include "../../third_party/xarchive/archive/archive.h"
#include "../../third_party/xarchive/archive/archive_entry.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <xi18n.h>

#ifdef XA_HOST
#include <sys/random.h>
#include <locale.h>
static const char *const xa_utf8_locale = setlocale(LC_CTYPE, "C.UTF-8");

extern "C" int archive_random(void *buffer, size_t n)
{
    return getrandom(buffer, n, 0) == (ssize_t)n ? ARCHIVE_OK : ARCHIVE_FATAL;
}

extern "C" void bz_internal_error(int)
{
    abort();
}
#else
extern "C" int archive_random(void *, size_t);
#endif

// The ISO and 7z writers need one seekable scratch file. Use an exclusive,
// private file and keep its name for cleanup on filesystems without open-unlink.
static char scratch[XA_PATH_MAX];

extern "C" int __archive_mktemp(const char *)
{
    unsigned long long nonce;
    if (scratch[0] || archive_random(&nonce, sizeof(nonce)) != 0) return -1;
    char name[XA_PATH_MAX];
    snprintf(name, sizeof(name), "/tmp/xarchive-%llu.tmp", nonce);
    struct stat st;
    if (lstat(name, &st) == 0) return -1;
    int fd = open(name, O_CREAT | O_EXCL | O_RDWR | O_NOFOLLOW, 0600);
    if (fd >= 0) strcpy(scratch, name);
    return fd;
}

extern "C"
{
    struct xa_rar;
    xa_rar *xa_rar_open(const char *, void *, int (*)(void *, void *, size_t));
    void xa_rar_close(xa_rar *);
    int xa_rar_failed(const xa_rar *);
    ssize_t xa_rar_read(xa_rar *, const void **);
}

static int read_exact(void *state, void *data, size_t n)
{
    XaVolumes *v = (XaVolumes *)state;
    if (v->position == v->size) return 1;
    while (n)
    {
        ssize_t got = v->read_data(data, n);
        if (got <= 0) return -1;
        n -= got;
        data = (uint8_t *)data + got;
    }
    return 0;
}

static ssize_t read_rar(struct archive *a, void *state, const void **out)
{
    ssize_t n = xa_rar_read((xa_rar *)state, out);
    if (n < 0) archive_set_error(a, EIO, "Incorrect password or damaged RAR archive");
    return n;
}

static ssize_t read_block(struct archive *, void *state, const void **out)
{
    XaVolumes *v = (XaVolumes *)state;
    *out = v->buffer;
    return v->read_data(v->buffer, sizeof(v->buffer));
}

static la_int64_t seek_block(struct archive *, void *state, la_int64_t offset, int whence)
{
    XaVolumes *v = (XaVolumes *)state;
    uint64_t start = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? v->position : v->size;
    if (offset < -(la_int64_t)start || offset > (la_int64_t)(v->size - start)) return ARCHIVE_FATAL;
    v->position = start + offset;
    return v->position;
}

static ssize_t write_block(struct archive *, void *state, const void *data, size_t size)
{
    return ((XaVolumes *)state)->write_data(data, size) ? (ssize_t)size : -1;
}

static bool single_file(int format)
{
    return format >= XA_FORMAT_GZ && format <= XA_FORMAT_ZST;
}

static int filter_for(int format)
{
    switch (format)
    {
    case XA_FORMAT_GZ: case XA_FORMAT_TGZ: return ARCHIVE_FILTER_GZIP;
    case XA_FORMAT_BZ2: case XA_FORMAT_TBZ: return ARCHIVE_FILTER_BZIP2;
    case XA_FORMAT_XZ: case XA_FORMAT_TXZ: return ARCHIVE_FILTER_XZ;
    case XA_FORMAT_ZST: case XA_FORMAT_TZST: return ARCHIVE_FILTER_ZSTD;
    default: return ARCHIVE_FILTER_NONE;
    }
}

static bool configure_reader(struct archive *a, int format)
{
    switch (filter_for(format))
    {
    case ARCHIVE_FILTER_GZIP: if (archive_read_support_filter_gzip(a)) return false; break;
    case ARCHIVE_FILTER_BZIP2: if (archive_read_support_filter_bzip2(a)) return false; break;
    case ARCHIVE_FILTER_XZ: if (archive_read_support_filter_xz(a)) return false; break;
    case ARCHIVE_FILTER_ZSTD: if (archive_read_support_filter_zstd(a)) return false; break;
    }
    switch (format)
    {
    case XA_FORMAT_ZIP: return !archive_read_support_format_zip_seekable(a);
    case XA_FORMAT_7Z: return !archive_read_support_format_7zip(a);
    case XA_FORMAT_RAR: return !archive_read_support_format_rar(a) && !archive_read_support_format_rar5(a);
    case XA_FORMAT_ISO: return !archive_read_support_format_iso9660(a);
    default:
        if (single_file(format))
            return !archive_read_support_format_raw(a) && !archive_read_support_format_empty(a);
        return !archive_read_support_format_tar(a);
    }
}

static bool read_entry(struct archive *a, struct archive_entry *entry, const char *destination,
                       XaListing *listing, XaSelection &selection, const char *raw_name, bool *password_needed)
{
    const char *name = raw_name ? raw_name : archive_entry_pathname_utf8(entry);
    if (!name) name = archive_entry_pathname(entry);
    if (!name || !valid_utf8(name) || !is_safe_archive_name(name) || strlen(name) >= XA_PATH_MAX ||
        archive_entry_symlink(entry) || archive_entry_hardlink(entry) || archive_entry_sparse_count(entry))
        return false;
    XaEntry item = {};
    item.is_dir = archive_entry_filetype(entry) == AE_IFDIR;
    item.encrypted = archive_entry_is_encrypted(entry) > 0;
    if (!item.is_dir && archive_entry_filetype(entry) != AE_IFREG) return false;
    while (name[0] == '.' && name[1] == '/') name += 2;
    if (item.is_dir && (!*name || !strcmp(name, "."))) return true;
    if (!*name || archive_entry_size(entry) < 0) return false;
    strcpy(item.name, name);
    size_t len = strlen(item.name);
    while (len && item.name[len - 1] == '/') item.name[--len] = 0;
    if (!len) return false;
    item.size = item.is_dir ? 0 : archive_entry_size(entry);
    if (listing && !raw_name) return listing->append(item);
    if (!selection.includes(item.name)) return true;
    const XaOptions &opt = selection.options;
    if (item.encrypted && !opt.password)
    {
        *password_needed = true;
        return false;
    }
    char path[XA_PATH_MAX];
    if (destination && !make_output_path(path, sizeof(path), destination, item.name)) return false;
    if (item.is_dir) return !destination || ensure_directory(path);
    int fd = -1;
    if (destination)
    {
        struct stat st;
        if (!ensure_parent_directory(path) || lstat(path, &st) == 0) return false;
        fd = open(path, O_CREAT | O_EXCL | O_NOFOLLOW | O_WRONLY, 0600);
        if (fd < 0) return false;
    }
    uint64_t done = 0;
    bool ok = true;
    unsigned char buffer[16384];
    for (;;)
    {
        if (opt.progress && !opt.progress(item.name, done, item.size)) { ok = false; break; }
        ssize_t n = archive_read_data(a, buffer, sizeof(buffer));
        if (!n) break;
        if (n < 0 || (uint64_t)n > 0x7fffffffffffffffULL - done ||
            (!raw_name && archive_entry_size_is_set(entry) && done + n > item.size) ||
            (fd >= 0 && !write_all(fd, buffer, n)))
        {
            ok = false;
            break;
        }
        done += n;
    }
    if (!raw_name && archive_entry_size_is_set(entry) && done != item.size) ok = false;
    if (fd >= 0 && close(fd) != 0) ok = false;
    if (!ok && fd >= 0) unlink(path);
    if (ok && listing)
    {
        item.size = done;
        ok = listing->append(item);
    }
    return ok;
}

int xa_read_extended(const char *path, const char *destination, XaListing *listing, XaSelection &selection,
                     char *error, size_t error_size)
{
    XaVolumes input = {};
    if (!input.open_input(path, error, error_size))
    {
        input.close_files(false);
        if (error && error_size && !*error)
            set_error(error, error_size, xapi_Translate(xa_language, "xarchive.error.archive_open_failed", "无法打开归档文件"));
        return -1;
    }
    int format = xa_path_format(path);
    if (!format) format = xa_detect_format(path);
    char raw[XA_PATH_MAX] = {};
    if (single_file(format))
    {
        const char *file = strrchr(input.base, '/');
        file = file ? file + 1 : input.base;
        memcpy(raw, file, xa_stem_length(file));
        if (!raw[0]) strcpy(raw, "data");
    }
    struct archive *a = archive_read_new();
    const char *password = selection.options.password;
    bool need_password = false;
    bool encrypted_rar = format == XA_FORMAT_RAR && password;
    xa_rar *rar = encrypted_rar ? xa_rar_open(password, &input, read_exact) : NULL;
    bool ok = a && configure_reader(a, format) &&
              (!password || !archive_read_add_passphrase(a, password)) &&
              (encrypted_rar ? (rar && !archive_read_open(a, rar, NULL, read_rar, NULL)) :
               (!archive_read_set_seek_callback(a, seek_block) &&
                !archive_read_open(a, &input, NULL, read_block, NULL))) &&
              archive_filter_code(a, 0) == filter_for(format);
    unsigned count = 0;
    while (ok)
    {
        struct archive_entry *entry;
        int result = archive_read_next_header(a, &entry);
        if (result == ARCHIVE_EOF) break;
        ok = result == ARCHIVE_OK && ++count <= XA_ENTRY_LIMIT &&
             read_entry(a, entry, destination, listing, selection, raw[0] ? raw : NULL, &need_password);
    }
    if (ok && raw[0] && !count)
    {
        XaEntry item = {};
        strcpy(item.name, raw);
        if (listing) ok = listing->append(item);
        else if (selection.includes(raw) && destination)
        {
            char output[XA_PATH_MAX];
            struct stat st;
            ok = make_output_path(output, sizeof(output), destination, raw) && ensure_parent_directory(output) &&
                 lstat(output, &st) != 0;
            if (ok)
            {
                int fd = open(output, O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW, 0600);
                ok = fd >= 0 && !close(fd);
            }
        }
    }
    if (xa_rar_failed(rar)) ok = false;
    if (!ok)
    {
        const char *message = a ? archive_error_string(a) : NULL;
        if (!password && message && (strstr(message, "7z password required") ||
            strstr(message, "Encryption is not supported") || strstr(message, "RAR encryption support unavailable")))
            need_password = true;
        if (need_password) message = xapi_Translate(xa_language, "xarchive.error.password", "需要归档密码");
        if (!message) message = xapi_Translate(xa_language, "xarchive.error.read_entry",
                                               "无法读取归档或写入目标，文件可能已存在");
        set_error(error, error_size, message);
    }
    if (a && archive_read_free(a) != ARCHIVE_OK) ok = false;
    xa_rar_close(rar);
    if (!input.close_files(false)) ok = false;
    return need_password ? XA_NEED_PASSWORD : ok ? 0 : -1;
}

struct Output
{
    struct archive *a;
    XaVolumes *parts;
    const XaOptions *options;
    int format;
};

static bool is_output(void *state, const char *path)
{
    return ((Output *)state)->parts->owns(path) || (scratch[0] && !strcmp(path, scratch));
}

static bool add_entry(void *state, const char *name, const char *path, uint64_t size)
{
    Output &out = *(Output *)state;
    if (!path && single_file(out.format)) return false;
    struct archive_entry *entry = archive_entry_new();
    if (!entry) return false;
    archive_entry_set_pathname(entry, name);
    archive_entry_set_filetype(entry, path ? AE_IFREG : AE_IFDIR);
    archive_entry_set_perm(entry, path ? 0644 : 0755);
    archive_entry_set_size(entry, size);
    bool ok = archive_write_header(out.a, entry) == ARCHIVE_OK;
    archive_entry_free(entry);
    if (ok && path)
    {
        int fd = open(path, O_RDONLY | O_NOFOLLOW);
        if (fd < 0) return false;
        unsigned char buffer[16384];
        for (uint64_t done = 0; ok && done < size;)
        {
            size_t chunk = size - done < sizeof(buffer) ? size - done : sizeof(buffer);
            ok = (!out.options->progress || out.options->progress(name, done, size)) &&
                 read_all(fd, buffer, chunk) && archive_write_data(out.a, buffer, chunk) == (ssize_t)chunk;
            done += chunk;
        }
        close(fd);
    }
    return ok && !archive_write_finish_entry(out.a);
}

static bool configure_writer(struct archive *a, int format, const XaOptions &options)
{
    if (archive_write_set_bytes_in_last_block(a, 1)) return false;
    switch (filter_for(format))
    {
    case ARCHIVE_FILTER_GZIP: if (archive_write_add_filter_gzip(a)) return false; break;
    case ARCHIVE_FILTER_XZ: if (archive_write_add_filter_xz(a)) return false; break;
    case ARCHIVE_FILTER_BZIP2: if (archive_write_add_filter_bzip2(a)) return false; break;
    case ARCHIVE_FILTER_ZSTD: if (archive_write_add_filter_zstd(a)) return false; break;
    }
    switch (format)
    {
    case XA_FORMAT_ZIP:
        if (archive_write_set_format_zip(a)) return false;
        return !options.password || (!archive_write_set_passphrase(a, options.password) &&
            !archive_write_set_format_option(a, "zip", "encryption", "aes256"));
    case XA_FORMAT_7Z:
        if (archive_write_set_format_7zip(a)) return false;
        return !options.password || (!archive_write_set_passphrase(a, options.password) &&
            !archive_write_set_format_option(a, "7zip", "encryption", options.encrypt_names ? "headers" : "aes256"));
    case XA_FORMAT_ISO: return !archive_write_set_format_iso9660(a);
    default: return single_file(format) ? !archive_write_set_format_raw(a) : !archive_write_set_format_pax_restricted(a);
    }
}

int xa_create_extended(const char *path, int format, const char *const *paths, size_t count, const XaOptions &options,
                       char *error, size_t error_size)
{
    if (format == XA_FORMAT_RAR || (single_file(format) && count != 1) ||
        (options.encrypt_names && (!options.password || format != XA_FORMAT_7Z)) ||
        (options.password && (!*options.password || (format != XA_FORMAT_ZIP && format != XA_FORMAT_7Z))))
    {
        set_error(error, error_size, xapi_Translate(xa_language, "xarchive.error.unsupported_create",
                  "不支持此创建选项。密码仅适用于 ZIP 和 7Z，单文件压缩仅接收一个文件"));
        return -1;
    }
    XaVolumes parts = {};
    struct archive *a = archive_write_new();
    Output output = {a, &parts, &options, format};
    XaWriter visitor = {&output, add_entry, is_output};
    parts.fd = -1;
    bool ok = a && configure_writer(a, format, options) && parts.open_output(path, options.volume_size) &&
              !archive_write_open(a, &parts, NULL, write_block, NULL) &&
              xa_visit_sources(&visitor, paths, count, error, error_size);
    if (a)
    {
        if (ok) ok = !archive_write_close(a);
        else archive_write_fail(a);
        if (!ok && archive_error_string(a)) set_error(error, error_size, archive_error_string(a));
        if (archive_write_free(a) != ARCHIVE_OK) ok = false;
    }
    if (scratch[0])
    {
        unlink(scratch);
        scratch[0] = 0;
    }
    if (!parts.close_files(!ok)) ok = false;
    if (!ok && error && error_size && !*error)
        set_error(error, error_size, xapi_Translate(xa_language, "xarchive.error.archive_write_failed", "写入归档失败"));
    return ok ? 0 : -1;
}
