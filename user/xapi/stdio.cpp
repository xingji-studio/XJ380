#include "./include/x3api.h"
#include "./include/libsys.h"

static FILE g_stdin  = {READ, 0, NULL, 0, 0, 0, 0, 1, 0, 0, NULL};
static FILE g_stdout = {WRITE, 0, NULL, 0, 0, 0, 0, 1, 0, 0, NULL};
static FILE g_stderr = {WRITE, 0, NULL, 0, 0, 0, 0, 1, 0, 0, NULL};

FILE *stdin  = &g_stdin;
FILE *stdout = &g_stdout;
FILE *stderr = &g_stderr;

static char   g_terminal_input[1024];
static size_t g_terminal_input_pos = 0;
static size_t g_terminal_input_len = 0;

extern "C" int read(int fd, char *buf, uint64_t len)
{
    return enter_syscall(SYS_READ, fd, (uint64_t)buf, len, 0, 0, 0);
}

extern "C" int write(int fd, char *buf, uint64_t len)
{
    return enter_syscall(SYS_WRITE, fd, (uint64_t)buf, len, 0, 0, 0);
}

static int terminal_write(const char *buffer, size_t total)
{
    if (buffer == NULL || total == 0) return 0;

    size_t written = 0;
    while (written < total)
    {
        char   chunk[900];
        size_t n = total - written;
        if (n >= sizeof(chunk)) n = sizeof(chunk) - 1;
        memcpy(chunk, buffer + written, n);
        chunk[n] = '\0';
        xapi_Output(chunk);
        written += n;
    }
    return (int)written;
}

static int terminal_read_char(void)
{
    if (g_terminal_input_pos >= g_terminal_input_len)
    {
        memset(g_terminal_input, 0, sizeof(g_terminal_input));
        xapi_Input(g_terminal_input);
        g_terminal_input_len = strlen(g_terminal_input);
        if (g_terminal_input_len < sizeof(g_terminal_input) - 1)
        {
            g_terminal_input[g_terminal_input_len++] = '\n';
            g_terminal_input[g_terminal_input_len]   = '\0';
        }
        g_terminal_input_pos = 0;
    }

    if (g_terminal_input_pos >= g_terminal_input_len) return EOF;
    return (unsigned char)g_terminal_input[g_terminal_input_pos++];
}

#define CANREAD(flag)  ((flag) & READ || (flag) & PLUS)
#define CANWRITE(flag) ((flag) & WRITE || (flag) & PLUS || (flag) & APPEND)

int feof(FILE *stream)
{ return stream->eof ? -1 : 0; }
int ferror(FILE *stream)
{ return stream != NULL && stream->err ? -1 : 0; }

void clearerr(FILE *stream)
{
    if (stream == NULL) return;
    stream->eof = 0;
    stream->err = 0;
}

int fseek(FILE *fp, int offset, int whence)
{
    if (fp == NULL || fp->standard) { return -1; }
    if (whence == 0) { fp->p = offset; }
    else if (whence == 1) { fp->p += offset; }
    else if (whence == 2) { fp->p = fp->fileSize + offset; }
    else
    {
        return -1;
    }
    return 0;
}

long ftell(FILE *stream)
{ return stream->p; }

static int file_writeback(FILE *fp)
{
    if (fp == NULL || fp->standard || !fp->dirty) return 0;
    UINT64 ret = xapi_WriteFile(fp->name, (char *)fp->buffer, fp->fileSize, 0);
    if ((int64_t)ret < 0)
    {
        fp->err = 1;
        return EOF;
    }
    fp->dirty = 0;
    return 0;
}

FILE *fopen(const char *filename, const char *mode)
{
    XFILE *xf = xapi_OpenFile((char *)filename);
    unsigned int flag = 0;
    FILE        *fp   = (FILE *)malloc(sizeof(FILE));
    fp->read_flag     = 0;
    while (*mode != '\0')
    {
        switch (*mode)
        {
        case 'a': flag |= APPEND; break;
        case 'b': break;
        case 'r': flag |= READ; break;
        case 'w': flag |= WRITE; break;
        case '+': flag |= PLUS; break;
        default: break;
        }
        mode++;
    }
    if (xf == NULL)
    {
        free(fp);
        return NULL;
    }
    if (xf->length <= 0)
    {
        if ((flag & READ) && !(flag & PLUS) && !(flag & WRITE) && !(flag & APPEND))
        {
            free(fp);
            xapi_CloseFile(xf);
            return NULL; // 找不到
        }
        if (flag & WRITE || flag & PLUS || flag & APPEND)
        {
            xapi_CreateFile((char *)filename);
            fp->read_flag = 2;
        }
    }
    if (flag & WRITE) { fp->fileSize = 0; }
    else
    {
        fp->fileSize = xf->length;
    }
    fp->bufferSize = 0;
    if (flag & READ || flag & PLUS || flag & APPEND) { fp->bufferSize = xf->length; }
    if (flag & WRITE || flag & PLUS || flag & APPEND) { fp->bufferSize += 100; }
    if (fp->bufferSize == 0) { fp->bufferSize = 1; }
    fp->buffer = (unsigned char *)(malloc(fp->bufferSize));
    if (fp->buffer == NULL)
    {
        free(fp);
        xapi_CloseFile(xf);
        return NULL;
    }
    if (flag & PLUS || flag & APPEND || flag & READ)
    {
        if (fp->read_flag != 2) fp->read_flag = 1;
    }
    fp->p   = 0;
    fp->eof = 0;
    if (flag & APPEND) { fp->p = fp->fileSize; }
    fp->name = (char *)(malloc(strlen(filename) + 1));
    strcpy(fp->name, filename);
    fp->mode     = flag;
    fp->err      = 0;
    fp->standard = 0;
    fp->dirty    = 0;
    //	printf("[fopen]BufferSize=%d\n",fp->bufferSize);
    xapi_CloseFile(xf);
    return fp;
}

FILE *freopen(const char *filename, const char *mode, FILE *stream)
{
    if (stream != NULL && !stream->standard) fclose(stream);
    return fopen(filename, mode);
}

FILE *tmpfile(void)
{
    return NULL;
}

char *tmpnam(char *str)
{
    static char name[L_tmpnam];
    char       *out = str != NULL ? str : name;
    snprintf(out, L_tmpnam, "/tmp/lua%u", (unsigned int)rand());
    return out;
}

int fclose(FILE *fp)
{
    if (fp == NULL) { return EOF; }
    if (fp->standard) { return EOF; }
    int ret = file_writeback(fp);
    free(fp->buffer);
    free(fp->name);
    free(fp);
    return ret;
}

int fgetc(FILE *stream)
{
    if (stream == NULL) return EOF;
    if (stream->standard)
    {
        if (stream == stdin)
        {
            int ch = terminal_read_char();
            if (ch == EOF) stream->eof = 1;
            return ch;
        }

        char ch = 0;
        int  ret = read(0, &ch, 1);
        if (ret <= 0) { stream->eof = 1; return EOF; }
        return (unsigned char)ch;
    }

    XFILE *xf = xapi_OpenFile(stream->name);
    if (!xf) { return EOF; }
    if (CANREAD(stream->mode))
    {
        if (stream->p >= stream->fileSize || stream->fileSize == -1)
        {
            stream->eof = 1;
            xapi_CloseFile(xf);
            return EOF;
        }
        else
        {
            if (stream->read_flag == 1)
            {
                memcpy(stream->buffer, xf->buffer, stream->fileSize);
                stream->read_flag = 0;
            }
            int ch = stream->buffer[stream->p++];
            xapi_CloseFile(xf);
            return ch;
        }
    }
    else
    {
        xapi_CloseFile(xf);
        return EOF;
    }
}

size_t fread(void *buffer, size_t size, size_t count, FILE *stream)
{
    if (CANREAD(stream->mode))
    {
        unsigned char *c_ptr = (unsigned char *)buffer;
        size_t         total = size * count;
        for (size_t i = 0; i < total; i++)
        {
            unsigned int ch = fgetc(stream);
            if (ch == EOF) { return size == 0 ? 0 : i / size; }
            else
            {
                c_ptr[i] = ch;
            }
        }
        return count;
    }
    else
    {
        return 0;
    }
}

size_t fwrite(const void *buffer, size_t size, size_t count, FILE *stream)
{
    if (stream == NULL || buffer == NULL) return 0;
    size_t total = size * count;
    if (stream->standard)
    {
        int fd  = (stream == stderr) ? 2 : 1;
        int ret = terminal_write((const char *)buffer, total);
        write(fd, (char *)buffer, total);
        return (ret < 0 || size == 0) ? 0 : (unsigned int)ret / size;
    }
    if (!CANWRITE(stream->mode)) return 0;

    size_t needed = stream->p + total;
    if (needed > stream->bufferSize)
    {
        size_t         new_size   = needed + 128;
        unsigned char *new_buffer = (unsigned char *)malloc(new_size);
        if (new_buffer == NULL)
        {
            stream->err = 1;
            return 0;
        }
        if (stream->buffer != NULL)
        {
            memcpy(new_buffer, stream->buffer, stream->fileSize);
            free(stream->buffer);
        }
        stream->buffer     = new_buffer;
        stream->bufferSize = new_size;
    }
    memcpy(stream->buffer + stream->p, buffer, total);
    stream->p += total;
    if (stream->p > stream->fileSize) stream->fileSize = stream->p;
    stream->dirty = 1;
    return count;
}

int ungetc(int c, FILE *fp)
{
    if (fp == NULL || fp->p == 0) { return EOF; }
    else
    {
        fp->p             -= 1;
        fp->buffer[fp->p]  = c;
        return c;
    }
}

int fflush(FILE *stream)
{
    if (stream == NULL) return 0;
    return file_writeback(stream);
}

int fputc(int c, FILE *stream)
{
    char ch = (char)c;
    return fwrite(&ch, 1, 1, stream) == 1 ? (unsigned char)ch : EOF;
}

int fputs(const char *str, FILE *stream)
{
    if (str == NULL) return EOF;
    unsigned int len = strlen(str);
    return fwrite(str, 1, len, stream) == len ? 0 : EOF;
}

char *fgets(char *str, int count, FILE *stream)
{
    if (str == NULL || count <= 0 || stream == NULL) return NULL;
    int i = 0;
    while (i < count - 1)
    {
        int ch = fgetc(stream);
        if (ch == EOF) break;
        str[i++] = (char)ch;
        if (ch == '\n') break;
    }
    if (i == 0) return NULL;
    str[i] = '\0';
    return str;
}

int puts(const char *str)
{
    if (fputs(str, stdout) == EOF) return EOF;
    return fputc('\n', stdout);
}

static int vfprintf_impl(FILE *stream, const char *fmt, va_list ap)
{
    char buffer[1024];
    int  ret = vsnprintf(buffer, sizeof(buffer), fmt, ap);
    if (ret <= 0) return ret;
    int write_len = ret;
    if (write_len >= (int)sizeof(buffer)) write_len = (int)sizeof(buffer) - 1;
    fwrite(buffer, 1, write_len, stream);
    return ret;
}

int printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int ret = vfprintf_impl(stdout, fmt, ap);
    va_end(ap);
    return ret;
}

int fprintf(FILE *stream, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int ret = vfprintf_impl(stream, fmt, ap);
    va_end(ap);
    return ret;
}

int setvbuf(FILE *, char *, int, size_t)
{
    return 0;
}
