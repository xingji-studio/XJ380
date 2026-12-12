// SPDX-License-Identifier: Apache-2.0
#pragma once

// Included by linux_abi_detector.c after its libc headers and fixture globals.
// Every failure records the exact semantic check, not just syscall presence.
static long test_file_contracts(const char *name, long nr)
{
    static const char contents[] = "0123456789abcdef";
    int fd = -1, other = -1, pathfd = -1, pipefd[2] = {-1, -1};
    int saved_error = 0;
    long result = -1;
    char actual[16];
    struct stat metadata;

#define ABI_EXPECT(expression, expected, stage)                                                        \
    do                                                                                                \
    {                                                                                                 \
        errno = 0;                                                                                    \
        long observed = (expression), wanted = (expected);                                             \
        int error = errno;                                                                            \
        if ((wanted < 0 && (observed != -1 || error != -wanted)) ||                                    \
            (wanted >= 0 && observed != wanted))                                                       \
        {                                                                                             \
            snprintf(probe_detail, sizeof(probe_detail), "%s: return=%ld errno=%d expected=%ld",      \
                     stage, observed, error, wanted);                                                  \
            saved_error = observed < 0 && error ? error : EIO;                                        \
            goto done;                                                                                \
        }                                                                                             \
    } while (0)
#define ABI_REQUIRE(condition, stage)                                                                  \
    do { if (!(condition)) { snprintf(probe_detail, sizeof(probe_detail), "%s", stage);                \
                             saved_error = EIO; goto done; } } while (0)

    fd = (int)syscall(SYS_openat, AT_FDCWD, temp_probe_path, O_RDWR | O_TRUNC | O_CLOEXEC, 0);
    if (fd < 0) { saved_error = errno; goto done; }
    ABI_EXPECT(syscall(SYS_write, fd, contents, 16), 16, "fixture.write");

    if (!strcmp(name, "lseek"))
    {
        ABI_EXPECT(syscall(nr, fd, 3, SEEK_HOLE), 16, "seek.hole");
        ABI_EXPECT(syscall(nr, fd, 0, SEEK_CUR), 16, "seek.hole_updates_offset");
        ABI_EXPECT(syscall(nr, fd, 3, SEEK_DATA), 3, "seek.data");
        ABI_EXPECT(syscall(nr, fd, 16, SEEK_DATA), -ENXIO, "seek.data_at_eof");
        ABI_EXPECT(syscall(nr, fd, 0, SEEK_CUR), 3, "seek.error_preserves_offset");
        ABI_EXPECT(syscall(nr, fd, -1L, SEEK_SET), -EINVAL, "seek.negative");
        ABI_EXPECT(syscall(nr, fd, INT64_MAX, SEEK_SET), INT64_MAX, "seek.maximum");
        ABI_EXPECT(syscall(nr, fd, 1, SEEK_CUR), -EINVAL, "seek.overflow");
    }
    else if (!strcmp(name, "ftruncate"))
    {
        ABI_EXPECT(syscall(SYS_lseek, fd, 12, SEEK_SET), 12, "truncate.position");
        ABI_EXPECT(syscall(nr, fd, 4), 0, "truncate.shrink");
        ABI_EXPECT(syscall(SYS_fstat, fd, &metadata), 0, "truncate.stat");
        ABI_REQUIRE(metadata.st_size == 4, "truncate.size");
        ABI_EXPECT(syscall(SYS_lseek, fd, 0, SEEK_CUR), 12, "truncate.preserves_offset");
        ABI_EXPECT(syscall(nr, fd, 8), 0, "truncate.extend");
        ABI_EXPECT(syscall(SYS_pread64, fd, actual, 8, 0), 8, "truncate.readback");
        ABI_REQUIRE(!memcmp(actual, "0123\0\0\0\0", 8), "truncate.zero_extension");
        ABI_EXPECT(syscall(nr, fd, -1L), -EINVAL, "truncate.negative");
        other = (int)syscall(SYS_openat, AT_FDCWD, temp_probe_path, O_RDONLY | O_CLOEXEC, 0);
        if (other < 0) { saved_error = errno; goto done; }
        ABI_EXPECT(syscall(nr, other, 0), -EINVAL, "truncate.readonly");
    }
    else if (!strcmp(name, "fadvise64"))
    {
        ABI_EXPECT(syscall(nr, fd, 0L, 0L, POSIX_FADV_NORMAL), 0, "advice.valid");
        ABI_EXPECT(syscall(nr, fd, -1L, 0L, POSIX_FADV_NORMAL), -EINVAL, "advice.negative_offset");
        ABI_EXPECT(syscall(nr, fd, 0L, -1L, POSIX_FADV_NORMAL), -EINVAL, "advice.negative_length");
        ABI_EXPECT(syscall(nr, fd, 0L, 0L, 6), -EINVAL, "advice.invalid_hint");
    }
    else if (!strcmp(name, "sync_file_range"))
    {
        ABI_EXPECT(syscall(nr, fd, 0L, 16L, 7), 0, "range.valid");
        ABI_EXPECT(syscall(nr, fd, -1L, 0L, 0), -EINVAL, "range.negative_offset");
        ABI_EXPECT(syscall(nr, fd, 0L, -1L, 0), -EINVAL, "range.negative_length");
        ABI_EXPECT(syscall(nr, fd, INT64_MAX - 1, 2L, 0), -EINVAL, "range.overflow");
        ABI_EXPECT(syscall(nr, fd, 0L, 0L, 8), -EINVAL, "range.invalid_flags");
    }
    else
    {
        ABI_EXPECT(syscall(nr, fd), 0, "sync.valid");
    }

    pathfd = (int)syscall(SYS_openat, AT_FDCWD, temp_probe_path, O_PATH | O_CLOEXEC, 0);
    if (pathfd < 0) { saved_error = errno; goto done; }
    if (!strcmp(name, "lseek")) ABI_EXPECT(syscall(nr, pathfd, 0L, SEEK_SET), -EBADF, "seek.opath");
    else if (!strcmp(name, "ftruncate")) ABI_EXPECT(syscall(nr, pathfd, 0L), -EBADF, "truncate.opath");
    else if (!strcmp(name, "fadvise64")) ABI_EXPECT(syscall(nr, pathfd, 0L, 0L, 0), -EBADF, "advice.opath");
    else if (!strcmp(name, "sync_file_range")) ABI_EXPECT(syscall(nr, pathfd, 0L, 0L, 0), -EBADF, "range.opath");
    else ABI_EXPECT(syscall(nr, pathfd), -EBADF, "sync.opath");

    ABI_EXPECT(syscall(SYS_pipe2, pipefd, O_CLOEXEC), 0, "fixture.pipe");
    if (!strcmp(name, "lseek")) ABI_EXPECT(syscall(nr, pipefd[0], 0L, SEEK_SET), -ESPIPE, "seek.pipe");
    else if (!strcmp(name, "ftruncate")) ABI_EXPECT(syscall(nr, pipefd[1], 0L), -EINVAL, "truncate.pipe");
    else if (!strcmp(name, "fadvise64")) ABI_EXPECT(syscall(nr, pipefd[0], 0L, 0L, 0), -ESPIPE, "advice.pipe");
    else if (!strcmp(name, "sync_file_range")) ABI_EXPECT(syscall(nr, pipefd[0], 0L, 0L, 0), -ESPIPE, "range.pipe");
    else ABI_EXPECT(syscall(nr, pipefd[0]), -EINVAL, "sync.pipe");
    result = 0;

done:
    for (unsigned index = 0; index < 2; ++index) if (pipefd[index] >= 0) close(pipefd[index]);
    if (pathfd >= 0) close(pathfd);
    if (other >= 0) close(other);
    if (fd >= 0) close(fd);
    errno = saved_error;
    return result;
#undef ABI_EXPECT
#undef ABI_REQUIRE
}
