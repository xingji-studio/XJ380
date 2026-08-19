#pragma once

#include <stdarg.h>
#include <stdint.h>

struct Writer;

int  init_serial();
void write_serial(char value);
void write_serial_string(const char *str);
void write_serial_dec(unsigned long long value);
void write_serial_hex(unsigned long long value);
int  write_serial_fmt(const char *fmt, ...);
void write_serial_fmt_heapless(const char *fmt, ...);
void serial_wprintf(const char *fmt, ...);

int    snprintf(char *buf, size_t size, const char *fmt, ...);
int    sprintf(char *buf, const char *fmt, ...);
size_t vwprintf(struct Writer *writer, const char *fmt, va_list args);

int printk(const char *fmt, ...);
int pr_debug(const char *fmt, ...);
int pr_warn(const char *fmt, ...);
int pr_info(const char *fmt, ...);
int pr_notice(const char *fmt, ...);
int pr_err(const char *fmt, ...);
