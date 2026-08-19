#pragma once

#include <stdint.h>

void     outb(uint16_t port, uint8_t value);
uint8_t  inb(uint16_t port);
void     outw(uint16_t port, uint16_t value);
uint16_t inw(uint16_t port);
void     outl(uint16_t port, uint32_t value);
uint32_t inl(uint16_t port);
void     insw(uint16_t port, void *buf, unsigned long count);
void     outsw(uint16_t port, const void *buf, unsigned long count);
void     insl(uint32_t port, void *addr, int count);
void     outsl(uint32_t port, const void *addr, int count);

void enable_intr();
void disable_intr();
void io_mfence();

#define close_interrupt disable_intr()
#define open_interrupt  enable_intr()
