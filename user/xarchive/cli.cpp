#include "archive.h"
#include "cli.h"
#include <xj380_i18n.h>

static int cli_language;

static const char *cli_tr(const char *key, const char *fallback)
{
    return xapi_Translate(cli_language, key, fallback);
}

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#ifdef XA_HOST
#include <termios.h>
#endif

static void print_usage()
{
    printf("%s", cli_tr("xarchive.cli.usage", "Usage: xarchive [--gui] [PATH]\n"
           "  -c ARCHIVE PATH... [--volume 100M] [--password] [--encrypt-names]\n"
           "  -x ARCHIVE [-C DIRECTORY] [--select PATH]... [--password]\n"
           "  -l ARCHIVE | -t ARCHIVE [--password]\n"
           "ZIP, TAR, 7Z, ISO, GZ, BZ2, XZ, ZST, TAR.* and RAR (read only).\n"
           "Use the password prompt or redirect stdin. Existing files are preserved.\n"));
}

// XAPI isatty() also returns true for redirected standard descriptors.
// A native shell paints its own input independently of the tty echo flag.
static bool read_password(char *password, size_t capacity)
{
#ifdef XA_HOST
    struct termios original = {};
    bool tty = isatty(0) == 1;
    if (tty)
    {
        if (tcgetattr(0, &original) < 0) return false;
        struct termios hidden = original;
        hidden.c_lflag &= ~ECHO;
        if (tcsetattr(0, TCSANOW, &hidden) < 0) return false;
        fprintf(stderr, "%s", cli_tr("xarchive.cli.password", "Password: "));
    }
#else
    struct stat info;
    if (fstat(0, &info) < 0 || (!S_ISREG(info.st_mode) && !S_ISFIFO(info.st_mode)))
        return xa_prompt_password(password, capacity);
#endif
    size_t n = 0;
    char c;
    ssize_t got;
    while ((got = read(0, &c, 1)) == 1 && c != '\n' && c != '\r')
    {
        if (!c || n + 1 >= capacity) { got = -1; break; }
        password[n++] = c;
    }
#ifdef XA_HOST
    if (tty)
    {
        if (tcsetattr(0, TCSANOW, &original) < 0) got = -1;
        fprintf(stderr, "\n");
    }
#endif
    password[n] = 0;
    c = 0;
    return got >= 0 && n;
}

static bool command(const char *value, const char *short_option, const char *long_option, const char *word,
                    const char *letter)
{
    return strcmp(value, short_option) == 0 || strcmp(value, long_option) == 0 ||
           strcmp(value, word) == 0 || strcmp(value, letter) == 0;
}

int xa_command_line(int argc, char **argv)
{
    cli_language = xj380_read_language();
    if (argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0))
    {
        print_usage();
        return 0;
    }
    if (argc < 3)
    {
        print_usage();
        return 2;
    }
    bool create = command(argv[1], "-c", "--create", "create", "c") || !strcmp(argv[1], "a");
    bool extract = command(argv[1], "-x", "--extract", "extract", "x");
    bool list = command(argv[1], "-l", "--list", "list", "l");
    bool test = command(argv[1], "-t", "--test", "test", "t");
    int format = xa_path_format(argv[2]);
    if ((!create && !extract && !list && !test) || (create && (!format || format == XA_FORMAT_RAR)))
    {
        print_usage();
        return 2;
    }
    XaOptions options = {};
    const char *destination = ".";
    bool prompt = false, positional = false;
    int count = 0;
    // Compact operands in place. Every retained path precedes the next unread option.
    for (int i = 3; i < argc; ++i)
    {
        if (create && !positional && !strcmp(argv[i], "--")) positional = true;
        else if (!positional && !strcmp(argv[i], "--password")) prompt = true;
        else if (!positional && create && !strcmp(argv[i], "--encrypt-names") && format == XA_FORMAT_7Z)
            prompt = options.encrypt_names = true;
        else if (!positional && create && !strcmp(argv[i], "--volume") && i + 1 < argc)
        {
            if (!xa_parse_volume(argv[++i], &options.volume_size)) return 2;
        }
        else if (extract && (!strcmp(argv[i], "-C") || !strcmp(argv[i], "--directory")) && i + 1 < argc)
            destination = argv[++i];
        else if (extract && !strcmp(argv[i], "--select") && i + 1 < argc)
        {
            ++i;
            if (!argv[i][0]) return 2;
            argv[3 + count++] = argv[i];
        }
        else if (create && (positional || strncmp(argv[i], "--", 2))) argv[3 + count++] = argv[i];
        else return 2;
    }
    if (create && !count) return 2;
    if (extract)
    {
        options.selection = argv + 3;
        options.selected = count;
    }
    char error[256] = {}, password[256] = {};
    int result = -1;
    if (prompt)
    {
        if (!read_password(password, sizeof(password)))
        {
            xa_clear_password(password, sizeof(password));
            fprintf(stderr, "%s", cli_tr("xarchive.cli.password_failed", "Cannot read password.\n"));
            return 1;
        }
        options.password = password;
    }
    if (list)
    {
        XaEntry *entries = NULL;
        size_t total = 0;
        result = xa_load_entries(argv[2], &entries, &total, error, sizeof(error), options);
        if (result == 0)
        {
            printf("%s", cli_tr("xarchive.cli.list_header", "       Size      Packed  Name\n"));
            for (size_t i = 0; i < total; ++i)
                printf("%10llu  %10llu  %c %s\n", (unsigned long long)entries[i].size,
                       (unsigned long long)entries[i].packed_size,
                       entries[i].is_dir ? 'd' : entries[i].encrypted ? '*' : '-', entries[i].name);
            printf(cli_tr("xarchive.cli.entry_count", "%llu entries\n"), (unsigned long long)total);
        }
        free(entries);
    }
    else if (extract)
    {
        result = xa_extract_archive(argv[2], destination, error, sizeof(error), options);
        if (!result) printf(cli_tr("xarchive.cli.extracted", "Extracted %s to %s\n"), argv[2], destination);
    }
    else if (test)
    {
        result = xa_test_archive(argv[2], error, sizeof(error), options);
        if (!result) printf(cli_tr("xarchive.cli.archive_ok", "Archive OK: %s\n"), argv[2]);
    }
    else
    {
        result = xa_create_archive(argv[2], format, argv + 3, count, error, sizeof(error), options);
        if (!result) printf(cli_tr("xarchive.cli.created", "Created %s\n"), argv[2]);
    }
    xa_clear_password(password, sizeof(password));
    if (result) fprintf(stderr, "xarchive: %s\n", error[0] ? error : cli_tr("xarchive.cli.operation_failed", "Operation failed"));
    return result ? 1 : 0;
}
