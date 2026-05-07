#pragma once

#include "../stdint.h"
#include "../krlibc.h"

#ifdef __cplusplus
extern "C" {
#endif

int read(int fd, char *buf, uint64_t len);
int write(int fd, char *buf, uint64_t len);

#define READ     0x2
#define WRITE    0x4
#define APPEND   0x8
#define BIN      0x0
#define PLUS     0x10
#define EOF      -1
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#define BUFSIZ   (4096 * 2)
#define _IOFBF   0
#define _IOLBF   1
#define _IONBF   2
#define L_tmpnam 32
#define getchar  getch
#define getc     fgetc

typedef struct FILE
{
    unsigned int   mode;
    unsigned int   fileSize;
    unsigned char *buffer;
    unsigned int   bufferSize;
    unsigned int   p;
    unsigned char  eof;
    unsigned char  err;
    unsigned char  standard;
    unsigned char  dirty;
    unsigned char  read_flag; // 0 needn't to read, 1 need to read
    char          *name;
} FILE;

extern FILE *stdin;
extern FILE *stdout;
extern FILE *stderr;

int          feof(FILE *stream);
int          ferror(FILE *stream);
void         clearerr(FILE *stream);
int          fseek(FILE *fp, int offset, int whence);
long         ftell(FILE *stream);
FILE        *fopen(const char *filename, const char *mode);
FILE        *freopen(const char *filename, const char *mode, FILE *stream);
FILE        *tmpfile(void);
char        *tmpnam(char *str);
int          fclose(FILE *fp);
int          fgetc(FILE *stream);
size_t       fread(void *buffer, size_t size, size_t count, FILE *stream);
size_t       fwrite(const void *buffer, size_t size, size_t count, FILE *stream);
int          ungetc(int c, FILE *fp);
int          fflush(FILE *stream);
int          fputc(int c, FILE *stream);
int          fputs(const char *str, FILE *stream);
char        *fgets(char *str, int count, FILE *stream);
int          puts(const char *str);
int          printf(const char *fmt, ...);
int          fprintf(FILE *stream, const char *fmt, ...);
int          setvbuf(FILE *stream, char *buf, int mode, size_t size);

#ifdef __cplusplus
}
#endif
