// SPDX-License-Identifier: Apache-2.0
#include "./include/xlaunch.h"
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace {
// Only bounded metadata is read: a desktop click must not load an entire
// Electron executable just to choose its launch environment. These layouts
// are ELF64 little endian, matching the loader's supported architecture.
struct ExecHeader
{
    uint8_t ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, programs, sections;
    uint32_t flags;
    uint16_t size, program_size, program_count, section_size, section_count, names;
};
struct ExecProgram
{
    uint32_t type, flags;
    uint64_t offset, address, physical, bytes, memory, alignment;
};
struct ExecSection
{
    uint32_t name, type;
    uint64_t flags, address, offset, bytes;
    uint32_t link, info;
    uint64_t alignment, entry_size;
};
struct ExecSymbol
{
    uint32_t name;
    uint8_t info, other;
    uint16_t section;
    uint64_t value, bytes;
};
static_assert(sizeof(ExecHeader) == 64 && sizeof(ExecProgram) == 56 &&
              sizeof(ExecSection) == 64 && sizeof(ExecSymbol) == 24, "ELF64 metadata layout");

struct ExecReader
{
    int fd, error;
    uint64_t size;
    size_t budget;

    bool range(uint64_t offset, uint64_t length) const
    {
        return offset <= size && length <= size - offset;
    }

    bool read(uint64_t offset, void *data, size_t length)
    {
        if (!range(offset, length) || length > budget)
        {
            error = -ENOEXEC;
            return false;
        }
        budget -= length;
        if (lseek(fd, offset, SEEK_SET) < 0) { error = -errno; return false; }
        size_t done = 0;
        while (done < length)
        {
            ssize_t got = ::read(fd, static_cast<char *>(data) + done, length - done);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) { error = got < 0 ? -errno : -ENOEXEC; return false; }
            done += size_t(got);
        }
        return true;
    }

    bool note(uint64_t offset, uint64_t length)
    {
        if (!range(offset, length)) { error = -ENOEXEC; return false; }
        uint64_t end = offset + length;
        while (end - offset >= 12)
        {
            uint32_t fields[3];
            if (!read(offset, fields, sizeof(fields))) return false;
            offset += 12;
            uint64_t names = (uint64_t(fields[0]) + 3) & ~3ULL;
            uint64_t bytes = (uint64_t(fields[1]) + 3) & ~3ULL;
            if (names > end - offset || bytes > end - offset - names) { error = -ENOEXEC; return false; }
            if (fields[0] == 6 && fields[1] == 4 && fields[2] == 0x58454e56)
            {
                char name[6];
                uint32_t version;
                if (!read(offset, name, sizeof(name)) || !read(offset + names, &version, sizeof(version))) return false;
                if (!memcmp(name, "XJ380", 6) && version == 1) return true;
            }
            offset += names + bytes;
        }
        return false;
    }
};

int probe_elf(ExecReader &reader)
{
    ExecHeader header;
    if (!reader.read(0, &header, sizeof(header))) return reader.error;
    if (header.ident[4] != 2 || header.ident[5] != 1 || header.ident[6] != 1 || header.machine != 62 ||
        header.version != 1 || header.size != sizeof(header) || (header.type != 2 && header.type != 3) ||
        !header.entry || header.program_size != sizeof(ExecProgram) || !header.program_count ||
        header.program_count > 4096 || !reader.range(header.programs, uint64_t(header.program_count) * sizeof(ExecProgram)))
        return -ENOEXEC;
    bool native = false, executable = false, interpreter = false;
    uint64_t jump_target = 0;
    for (unsigned index = 0; index < header.program_count; ++index)
    {
        ExecProgram program;
        if (!reader.read(header.programs + index * sizeof(program), &program, sizeof(program))) return reader.error;
        if (!reader.range(program.offset, program.bytes)) return -ENOEXEC;
        if (program.type == 3)
        {
            char path[256];
            if (interpreter || program.bytes < 2 || program.bytes >= sizeof(path)) return -ENOEXEC;
            if (!reader.read(program.offset, path, size_t(program.bytes))) return reader.error;
            if (path[program.bytes - 1] || memchr(path, 0, size_t(program.bytes - 1)) || path[0] != '/')
                return -ENOEXEC;
            interpreter = true;
            native |= !strcmp(path, "/system/lib/ld-xj380-x86_64.so.1");
        }
        if (program.type == 4) native |= reader.note(program.offset, program.bytes);
        if (reader.error) return reader.error;
        if (program.type == 1 && (program.flags & 1) && header.entry >= program.address &&
            header.entry - program.address < program.bytes)
        {
            executable = true;
            uint64_t displacement = header.entry - program.address;
            uint8_t entry[9] = {};
            size_t count = program.bytes - displacement < sizeof(entry) ? size_t(program.bytes - displacement) : sizeof(entry);
            if (!reader.read(program.offset + displacement, entry, count)) return reader.error;
            unsigned prefix = count >= 4 && !memcmp(entry, "\xf3\x0f\x1e\xfa", 4) ? 4 : 0;
            if (count - prefix >= 5 && entry[prefix] == 0xe9)
            {
                int32_t relative;
                memcpy(&relative, entry + prefix + 1, sizeof(relative));
                jump_target = header.entry + prefix + 5 + int64_t(relative);
            }
            else if (count - prefix >= 2 && entry[prefix] == 0xeb)
                jump_target = header.entry + prefix + 2 + int64_t(int8_t(entry[prefix + 1]));
        }
    }
    if (!executable) return -ENOEXEC; // A shared library is not a desktop application.
    if (native) return XLAUNCH_NATIVE;
    if (header.section_count)
    {
        if (header.section_size != sizeof(ExecSection) || header.section_count > 4096 ||
            !reader.range(header.sections, uint64_t(header.section_count) * sizeof(ExecSection))) return -ENOEXEC;
        for (unsigned index = 0; index < header.section_count; ++index)
        {
            ExecSection section;
            if (!reader.read(header.sections + index * sizeof(section), &section, sizeof(section))) return reader.error;
            if (section.type == 7 && reader.note(section.offset, section.bytes)) return XLAUNCH_NATIVE;
            if (reader.error) return reader.error;
            if (section.type != 2) continue;
            if (section.entry_size != sizeof(ExecSymbol) || section.bytes % sizeof(ExecSymbol) ||
                section.link >= header.section_count || section.bytes > 16 * 1024 * 1024) return -ENOEXEC;
            ExecSection strings;
            if (!reader.read(header.sections + section.link * sizeof(strings), &strings, sizeof(strings))) return reader.error;
            if (strings.type != 3 || !reader.range(strings.offset, strings.bytes)) return -ENOEXEC;
            // Legacy native executables have xapi_start at the actual entry
            // (or the entry jumps to it), exactly as in environment_elf.cpp.
            ExecSymbol symbols[128];
            for (uint64_t offset = 0; offset < section.bytes;)
            {
                size_t bytes = section.bytes - offset < sizeof(symbols) ? size_t(section.bytes - offset) : sizeof(symbols);
                if (!reader.read(section.offset + offset, symbols, bytes)) return reader.error;
                for (size_t i = 0; i < bytes / sizeof(ExecSymbol); ++i)
                {
                    const ExecSymbol &symbol = symbols[i];
                    if (!symbol.section || (symbol.info & 15) != 2 ||
                        (symbol.value != header.entry && (!jump_target || symbol.value != jump_target))) continue;
                    if (symbol.name > strings.bytes || strings.bytes - symbol.name < 11) continue;
                    char name[11];
                    if (!reader.read(strings.offset + symbol.name, name, sizeof(name))) return reader.error;
                    if (!memcmp(name, "xapi_start", sizeof(name))) return XLAUNCH_NATIVE;
                }
                offset += bytes;
            }
        }
    }
    return interpreter || header.ident[7] == 0 || header.ident[7] == 3 ? XLAUNCH_LINUX : -ENOEXEC;
}

int probe_path(const char *path, unsigned depth);

int probe_fd(int fd, unsigned depth)
{
    struct stat info = {};
    if (fstat(fd, &info) < 0) return -errno;
    if (!S_ISREG(info.st_mode)) return XLAUNCH_DOCUMENT;
    ExecReader reader{fd, 0, uint64_t(info.st_size), 32 * 1024 * 1024};
    uint8_t magic[4];
    if (reader.size < sizeof(magic)) return XLAUNCH_DOCUMENT;
    if (!reader.read(0, magic, sizeof(magic))) return reader.error;
    if (!memcmp(magic, "\177ELF", 4)) return probe_elf(reader);
    if (!memcmp(magic, "$EPF", 4)) return reader.size >= 64 ? XLAUNCH_NATIVE : -ENOEXEC;
    if (magic[0] != '#' || magic[1] != '!') return XLAUNCH_DOCUMENT;
    char line[256] = {};
    size_t length = reader.size < sizeof(line) - 1 ? size_t(reader.size) : sizeof(line) - 1;
    if (!reader.read(0, line, length)) return reader.error;
    char *end = static_cast<char *>(memchr(line, '\n', length));
    if (!end && reader.size > length) return -ENOEXEC;
    if (end) *end = 0;
    char *interpreter = line + 2;
    while (*interpreter == ' ' || *interpreter == '\t') ++interpreter;
    end = interpreter;
    while (*end && *end != ' ' && *end != '\t' && *end != '\r') ++end;
    *end = 0;
    if (*interpreter != '/') return -ENOEXEC;
    int kind = probe_path(interpreter, depth + 1);
    return kind == XLAUNCH_DOCUMENT ? -ENOEXEC : kind;
}

int probe_path(const char *path, unsigned depth)
{
    if (!path || !*path) return -EINVAL;
    if (depth > 4) return -ELOOP;
    // A FIFO must not block the desktop while we inspect its type.
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return -errno;
    int result = probe_fd(fd, depth);
    close(fd);
    return result;
}
} // namespace

extern "C" int xj380_probe_executable(const char *path)
{
    return probe_path(path, 0);
}
