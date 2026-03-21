#include "x3api.h"

static int fail_test(const char *name, int code)
{
    xapi_OutputSerial((char *)"krlibc_test: fail ");
    xapi_OutputSerial((char *)name);
    xapi_OutputSerial((char *)"\n");
    return code;
}

static bool expect_string(const char *actual, const char *expected)
{
    return strcmp(actual, expected) == 0;
}

int main(int argc, char *argv[], char *envp[])
{
    (void)argc;
    (void)argv;
    (void)envp;

    char buffer[128];
    memset(buffer, 0, sizeof(buffer));
    int written = snprintf(buffer, sizeof(buffer), "%c", 'A');
    if (written != 1 || !expect_string(buffer, "A")) return fail_test("%c", 1);

    memset(buffer, 0, sizeof(buffer));
    written = snprintf(buffer, sizeof(buffer), "%s", "hello");
    if (written != 5 || !expect_string(buffer, "hello")) return fail_test("%s", 2);

    memset(buffer, 0, sizeof(buffer));
    written = snprintf(buffer, sizeof(buffer), "%u", 12345U);
    if (written != 5 || !expect_string(buffer, "12345")) return fail_test("%u", 3);

    memset(buffer, 0, sizeof(buffer));
    written = snprintf(buffer, sizeof(buffer), "%llu", 1234567890123ULL);
    if (written != 13 || !expect_string(buffer, "1234567890123")) return fail_test("%llu", 4);

    memset(buffer, 0, sizeof(buffer));
    written = snprintf(buffer, sizeof(buffer), "%x", 0x2aU);
    if (written != 2 || !expect_string(buffer, "2a")) return fail_test("%x", 5);

    memset(buffer, 0, sizeof(buffer));
    written = snprintf(buffer, sizeof(buffer), "[%4c]", 'Z');
    if (written != 6 || !expect_string(buffer, "[   Z]")) return fail_test("%4c", 6);

    char small[5];
    memset(small, 0, sizeof(small));
    written = snprintf(small, sizeof(small), "hello world");
    if (written != 11 || !expect_string(small, "hell")) return fail_test("truncate", 7);

    memset(buffer, 0, sizeof(buffer));
    written = sprintf(buffer, "X%cY", 'B');
    if (written != 3 || !expect_string(buffer, "XBY")) return fail_test("sprintf-%c", 8);

    xapi_OutputSerial((char *)"krlibc_test: ok\n");
    return 0;
}
